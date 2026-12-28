"""Work that takes a while: one job after the other, in a thread of its own."""
import contextlib
import os
import pathlib
import shutil
import subprocess
import tempfile
import threading
import time

from . import card, known, mmce_disc, names, source


@contextlib.contextmanager
def scratch():
    """A folder for a while. If something cannot be removed at once (a virus scanner has it open), that is not the job's failure."""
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
    pass


class Job:
    def __init__(self, kind, title, work, bytes_=0):
        self.id, self.kind, self.title, self.work = 0, kind, title, work
        self.state, self.text, self.error, self.note, self.done, self.bytes, self.begin, self.end, self.stop, self.result = 'waiting', '', '', '', 0, bytes_, 0, 0, False, None

    def progress(self, done, whole):
        if self.stop:
            raise Stopped
        self.done, self.bytes = done, whole

    def warn(self, text):
        self.note = '. '.join(filter(None, (self.note, text)))

    def view(self):
        now = self.end or time.time()
        speed = self.done / (now - self.begin) if self.begin and now - self.begin > 1 else 0
        return dict(id=self.id, kind=self.kind, title=self.title, state=self.state, text=self.text, error=self.error, note=self.note, done=self.done, bytes=self.bytes, speed=int(speed),
                    left=int((self.bytes - self.done) / speed) if speed and self.state == 'running' else None, result=self.result)


class Queue:
    def __init__(self):
        self.jobs, self.count, self.lock, self.wake = [], 0, threading.Lock(), threading.Event()
        threading.Thread(target=self.run, daemon=True).start()

    def add(self, *jobs):
        with self.lock:
            for job in jobs:
                self.count += 1
                job.id = self.count
                self.jobs.append(job)
        self.wake.set()

    def run(self):
        while True:
            with self.lock:
                job = next((j for j in self.jobs if j.state == 'waiting'), None)
                if job:
                    job.state, job.begin = 'running', time.time()
                else:
                    self.wake.clear()
            if not job:
                self.wake.wait()
                continue
            state = 'done'
            try:
                job.result = job.work(job)
                job.done = job.bytes
            except Stopped:
                state = 'stopped'
            except Exception as e:              # whatever it is: the next job goes on
                job.error, state = str(e) or type(e).__name__, 'failed'
            job.end, job.state = time.time(), state

    def cancel(self, number):
        with self.lock:
            for job in self.jobs:
                if job.id == number and job.state in ('waiting', 'running'):
                    job.stop = True
                    if job.state == 'waiting':
                        job.state = 'stopped'

    def clear(self):
        with self.lock:
            self.jobs = [j for j in self.jobs if j.state in ('waiting', 'running')]

    def view(self):
        with self.lock:
            return [j.view() for j in self.jobs]


def subchannel(path, image):
    """The .sbi or .lsd file beside a packed image goes beside the unpacked one, if that has none."""
    ends = '.lsd', '.sbi'
    if not any(image.with_suffix(e).exists() for e in ends):
        for f in path.parent.iterdir():
            if f.stem == path.stem and f.suffix.lower() in ends:
                shutil.copy(f, image.with_suffix(f.suffix.lower()))


def make_image(path, folder):
    """The job for one disc: path to folder/STEM.mmcd."""
    path, folder = pathlib.Path(path), pathlib.Path(folder)
    stem = names.clean(path.stem)
    out = folder / (stem + '.mmcd')

    def work(job):
        folder.mkdir(parents=True, exist_ok=True)
        part = out.with_name(out.name + '.part')

        def write(image):
            job.text = 'Writing the image'
            text = None if image.suffix.lower() == '.cue' else source.sheet(image)
            mmce_disc.pack(image if text is None else image.with_suffix('.cue'), part, text, job.progress, job.warn)
        try:
            if path.suffix.lower() == '.chd':
                with scratch() as temp:
                    job.text = 'Unpacking the CHD image'
                    cue = temp / (stem + '.cue')
                    run = subprocess.Popen([source.chdman() or 'chdman', 'extractcd', '-i', str(path), '-o', str(cue), '-ob', str(cue.with_suffix('.bin'))], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                    while run.poll() is None:
                        if job.stop:
                            run.kill()
                            run.wait()
                            raise Stopped
                        time.sleep(0.2)
                    if run.returncode:
                        raise ValueError('chdman: ' + run.stderr.read().decode('utf-8', 'replace').strip().splitlines()[-1][:200])
                    job.text = 'Writing the image'
                    subchannel(path, cue)
                    mmce_disc.pack(cue, part, progress=job.progress, warn=job.warn)
            elif path.suffix.lower() == '.zip':
                with scratch() as temp:
                    job.text = 'Unpacking the archive'

                    def going_on():
                        if job.stop:
                            raise Stopped
                    image = source.unpack(path, temp, going_on)
                    subchannel(path, image)
                    write(image)
            else:
                write(path)
            job.text = 'Finishing'
            with open(part, 'rb+') as f:
                os.fsync(f.fileno())
            card.put_in_place(part, out)
        except BaseException:
            with contextlib.suppress(OSError):  # the reason is more important
                part.unlink(missing_ok=True)
            raise
        job.text = ''
        job.warn(known.about(card.image(out)['id'])['known'])
        if names.disc_number(stem):
            card.write_playlist(folder, names.game_name(stem))
        return str(out)
    return out, work


def refresh_programs(paths):
    """Images of an older mmce_disc.py: the list of the programs on the disc."""
    def work(job):
        whole = sum(os.path.getsize(p) for p in paths) or 1
        done = 0
        for p in paths:
            job.text = pathlib.Path(p).stem
            job.progress(done, whole)
            with open(p, 'r+b') as f:
                mmce_disc.put_programs(f)
            done += os.path.getsize(p)
        job.text = ''
    return work
