"""Work that takes a while: one job after the other, in a thread of its own."""
import contextlib
import os
import pathlib
import shutil
import subprocess
import tempfile
import threading
import time

from . import files, images, known, library, mmce_disc, names, preparing, source

ACTIVE = ('waiting', 'running')         # the states of a job that has not ended


@contextlib.contextmanager
def scratch():
    """A folder for a while. If something cannot be removed at once (a virus scanner has it open),
    that is not the job's failure."""
    folder = tempfile.mkdtemp(prefix='mmce-companion-')
    try:
        yield pathlib.Path(folder)
    finally:
        for wait in (0, 0.5, 2):
            time.sleep(wait)
            shutil.rmtree(folder, ignore_errors=True)
            if not os.path.exists(folder):
                break


class Stopped(Exception):
    """Somebody pressed Stop."""


class Job:
    """One piece of work. work(job) does it; it reports through progress() and warn()."""

    def __init__(self, kind, title, work, bytes_=0):
        self.id = 0                     # the queue gives it
        self.kind = kind
        self.title = title
        self.work = work
        self.state = 'waiting'          # then running, then done, failed or stopped
        self.text = ''                  # what it does right now
        self.error = ''
        self.note = ''                  # warnings
        self.done = 0                   # of `bytes`
        self.bytes = bytes_
        self.begin = 0                  # time.time()
        self.end = 0
        self.stop = False               # asked for
        self.result = None              # what work() returned

    def progress(self, done, whole):
        """Also the place where a job notices that it is to stop."""
        if self.stop:
            raise Stopped
        self.done, self.bytes = done, whole

    def warn(self, text):
        self.note = '. '.join(filter(None, (self.note, text)))

    def view(self):
        """What the page shows; speed in bytes a second, left in seconds or None."""
        now = self.end or time.time()
        speed = 0
        if self.begin and now - self.begin > 1:
            speed = self.done / (now - self.begin)
        left = None
        if speed and self.state == 'running':
            left = int((self.bytes - self.done) / speed)
        return dict(id=self.id, kind=self.kind, title=self.title, state=self.state, text=self.text,
                    error=self.error, note=self.note, done=self.done, bytes=self.bytes, speed=int(speed),
                    left=left, result=self.result)


class Queue:
    """The jobs, and the thread that does them."""

    def __init__(self):
        self.jobs = []
        self.count = 0                  # the last id
        self.lock = threading.Lock()
        self.wake = threading.Event()
        threading.Thread(target=self.run, daemon=True).start()

    def add(self, *jobs):
        with self.lock:
            for job in jobs:
                self.count += 1
                job.id = self.count
                self.jobs.append(job)
        self.wake.set()

    def run(self):
        """The thread."""
        while True:
            job = self.take()
            if job:
                run_job(job)
            else:
                self.wake.wait()

    def take(self):
        """The next waiting job, now running; None if there is none."""
        with self.lock:
            job = next((j for j in self.jobs if j.state == 'waiting'), None)
            if job:
                job.state, job.begin = 'running', time.time()
            else:
                self.wake.clear()       # inside the lock: add() cannot slip in between
            return job

    def cancel(self, number):
        with self.lock:
            for job in self.jobs:
                if job.id == number and job.state in ACTIVE:
                    job.stop = True
                    if job.state == 'waiting':
                        job.state = 'stopped'

    def clear(self):
        with self.lock:
            self.jobs = [j for j in self.jobs if j.state in ACTIVE]

    def view(self):
        with self.lock:
            return [j.view() for j in self.jobs]


def run_job(job):
    """Does the work of one job and notes how it ended."""
    state = 'done'
    try:
        job.result = job.work(job)
        job.done = job.bytes
    except Stopped:
        state = 'stopped'
    except Exception as e:              # whatever it is: the next job goes on
        job.error, state = str(e) or type(e).__name__, 'failed'
    job.end, job.state = time.time(), state


# ---- making an image ----
def make_image(path, folder):
    """(out, work) for one disc: work(job) makes folder/STEM.mmcd from path."""
    path, folder = pathlib.Path(path), pathlib.Path(folder)
    stem = names.clean(path.stem)
    out = folder / (stem + '.mmcd')

    def work(job):
        folder.mkdir(parents=True, exist_ok=True)
        part = out.with_name(out.name + '.part')        # the image appears under its name when it is whole
        try:
            suffix = path.suffix.lower()
            if suffix == '.chd':
                from_chd(job, path, stem, part)
            elif suffix == '.zip':
                from_zip(job, path, part)
            else:
                write_image(job, path, part)
            job.text = 'Finishing'
            with open(part, 'rb+') as f:
                os.fsync(f.fileno())
            files.put_in_place(part, out)
        except BaseException:
            with contextlib.suppress(OSError):  # the reason is more important
                part.unlink(missing_ok=True)
            raise
        finish_image(job, out, folder, stem)
        return str(out)
    return out, work


def write_image(job, image, part):
    """From a CUE, ISO, BIN or IMG file; an image without a CUE sheet gets one in memory."""
    job.text = 'Writing the image'
    text = None
    if image.suffix.lower() != '.cue':
        text = source.sheet(image)
    cue = image
    if text is not None:
        cue = image.with_suffix('.cue')
    mmce_disc.pack(cue, part, text, job.progress, job.warn)


def from_zip(job, path, part):
    with scratch() as temp:
        job.text = 'Unpacking the archive'

        def going_on():
            if job.stop:
                raise Stopped
        image = source.unpack(path, temp, going_on)
        subchannel(path, image)
        write_image(job, image, part)


def from_chd(job, path, stem, part):
    with scratch() as temp:
        job.text = 'Unpacking the CHD image'
        cue = temp / (stem + '.cue')
        run_chdman(job, path, cue)
        job.text = 'Writing the image'
        subchannel(path, cue)
        mmce_disc.pack(cue, part, progress=job.progress, warn=job.warn)


def run_chdman(job, path, cue):
    """Unpacks a CHD image into cue and the BIN file beside it; can be stopped."""
    command = [source.chdman() or 'chdman', 'extractcd', '-i', str(path), '-o', str(cue),
               '-ob', str(cue.with_suffix('.bin'))]
    run = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    while run.poll() is None:
        if job.stop:
            run.kill()
            run.wait()
            raise Stopped
        time.sleep(0.2)
    if run.returncode:
        complaint = run.stderr.read().decode('utf-8', 'replace').strip().splitlines()[-1]
        raise ValueError('chdman: ' + complaint[:200])


def subchannel(path, image):
    """The .sbi or .lsd file beside a packed image goes beside the unpacked one, if that has none."""
    ends = '.lsd', '.sbi'
    if any(image.with_suffix(e).exists() for e in ends):
        return
    for f in path.parent.iterdir():
        if f.stem == path.stem and f.suffix.lower() in ends:
            shutil.copy(f, image.with_suffix(f.suffix.lower()))


def finish_image(job, out, folder, stem):
    """After the image is in place: the warning for its game, and the playlist."""
    job.text = ''
    job.warn(known.about(images.image(out)['id'])['known'])
    if names.disc_number(stem):
        library.write_playlist(folder, names.game_name(stem))


# ---- older images ----
def refresh_programs(paths):
    """The work for images of an older mmce_disc.py: the list of the programs on the disc."""
    def work(job):
        whole = sum(os.path.getsize(p) for p in paths) or 1
        done = 0
        for p in paths:
            job.text = pathlib.Path(p).stem
            job.progress(done, whole)
            with preparing.writing, open(p, 'r+b') as f:
                mmce_disc.put_programs(f)
            done += os.path.getsize(p)
        job.text = ''
    return work
