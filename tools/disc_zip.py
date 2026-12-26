"""A game in a ZIP archive with its CUE sheet: which files belong to it, without unpacking anything else."""
import pathlib
import re
import stat


def decode_cue(raw):
    try:
        return raw.decode('utf-8-sig')
    except UnicodeDecodeError:
        return raw.decode('cp1252')


def cue_files(text):
    """The BIN files of a sheet, and its tracks and indexes as lists of words."""
    files, layout, data = [], [], False
    for line in text.lstrip('\ufeff').splitlines():
        match = re.match(r'^\s*FILE\s+(?:"([^"]+)"|(\S+))\s+BINARY\s*$', line, re.I)
        if match:
            name = (match[1] or match[2]).replace('\\', '/')
            if not name or '\0' in name or ':' in name or name.startswith('/'):
                raise ValueError('CUE FILE must be a relative BINARY path')
            files.append(name)
            layout.append(['FILE', str(len(files) - 1)])
        elif re.match(r'^\s*FILE\b', line, re.I):
            raise ValueError('Only BINARY backing files are supported')
        elif re.match(r'^\s*(TRACK|INDEX|PREGAP|POSTGAP)\b', line, re.I):
            fields = line.upper().split()
            layout.append(fields)
            if fields[0] == 'TRACK':
                if len(fields) != 3 or not files:
                    raise ValueError('Invalid CUE TRACK')
                if fields[2] in ('MODE2/2352', 'MODE1/2352', 'MODE1/2048'):
                    data = True
                elif fields[2] != 'AUDIO':
                    raise ValueError('Unsupported CUE track mode: ' + fields[2])
    if not files or not data:
        raise ValueError('CUE has no supported PS1 data track')
    return files, layout


def zip_index(zipped):
    entries = {}
    for info in zipped.infolist():
        if info.is_dir():
            continue
        name = info.filename.replace('\\', '/')
        if name.startswith('/') or ':' in name or '..' in pathlib.PurePosixPath(name).parts:
            continue  # Unreferenced malicious members are never extracted.
        key = name.casefold()
        if key in entries:
            raise ValueError('Ambiguous case-insensitive ZIP paths')
        entries[key] = info
    return entries


def archive_path(parent, relative):
    parts = []
    for part in (pathlib.PurePosixPath(parent.replace('\\', '/')).parent / relative).parts:
        if part in ('', '.'):
            continue
        if part == '..':
            if not parts:
                raise ValueError('Archive reference escapes its root')
            parts.pop()
        else:
            parts.append(part)
    return '/'.join(parts)


def zip_member(entries, name):
    try:
        info = entries[name.casefold()]
    except KeyError:
        raise ValueError('Missing archive backing file: ' + name) from None
    if stat.S_ISLNK(info.external_attr >> 16):
        raise ValueError('Archive backing file is a symlink')
    if info.flag_bits & 1:
        raise ValueError('Encrypted archive member')
    return info
