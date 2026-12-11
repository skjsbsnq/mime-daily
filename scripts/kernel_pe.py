"""Read-only PE inputs used by the optional kernel import and layout audits."""

from contextlib import contextmanager


MACHINES = {"x64": 0x8664, "arm64": 0xaa64, "x86": 0x14c}


@contextmanager
def open_image(path, arch, directories=None):
    try:
        import pefile
    except ImportError as exc:
        raise ValueError("PE inspection requires the Python pefile package") from exc
    try:
        with pefile.PE(str(path), fast_load=True) as image:
            if (image.FILE_HEADER.Machine != MACHINES[arch]
                    or image.OPTIONAL_HEADER.Magic != (0x10b if arch == "x86" else 0x20b)):
                raise ValueError(f"{path}: image architecture differs from {arch}")
            if directories:
                image.parse_data_directories(directories=list(directories))
            for index, attribute in (directories or {}).items():
                entries = image.OPTIONAL_HEADER.DATA_DIRECTORY
                if index < len(entries) and entries[index].VirtualAddress and not getattr(image, attribute, None):
                    raise ValueError(f"{path}: unreadable PE directory {index}")
            yield image
    except pefile.PEFormatError as exc:
        raise ValueError(f"{path}: {exc}") from exc
