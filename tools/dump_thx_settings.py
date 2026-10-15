"""Dump THX Spatial headphone settings stored as protobuf in the registry.

The APO keeps its settings in HKLM\\Software\\RAZER\\THX Spatial\\Settings as
serialized dysonics...headphones.Settings messages. The schema is read from the
FileDescriptorProto embedded in RZTHXHPAPO.dll, so field names are exact.
"""
import sys
import winreg

from google.protobuf import descriptor_pb2, descriptor_pool, message_factory, text_format

from extract_proto_schema import DLL, descriptor_bytes, varint

KEY = r"Software\RAZER\THX Spatial\Settings"
PACKAGE = "dysonics.protobufs.apo.razer.pid22AD.headphones"


def settings_class(dll=DLL):
    fdp = descriptor_pb2.FileDescriptorProto.FromString(descriptor_bytes(open(dll, "rb").read()))
    pool = descriptor_pool.DescriptorPool()
    pool.Add(fdp)
    return message_factory.GetMessageClass(pool.FindMessageTypeByName(f"{PACKAGE}.Settings"))


def valid_prefix(buf):
    """Return the leading bytes that form whole top-level fields.

    The service writes a fixed-size buffer, so the serialized message is
    followed by unrelated leftover memory.
    """
    i = 0
    while i < len(buf):
        try:
            key, j = varint(buf, i)
            num, wire = key >> 3, key & 7
            if num == 0:
                break
            if wire == 0:
                _, j = varint(buf, j)
            elif wire == 2:
                n, j = varint(buf, j)
                j += n
            elif wire == 5:
                j += 4
            elif wire == 1:
                j += 8
            else:
                break
        except IndexError:
            break
        if j > len(buf):
            break
        i = j
    return buf[:i]


def read_value(name):
    sub, _, value = name.rpartition("\\")
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, f"{KEY}\\{sub}") as k:
        data, _ = winreg.QueryValueEx(k, value)
    return valid_prefix(bytes(data))


def main():
    Settings = settings_class()
    for name in sys.argv[1:] or ["Devices\\HP_22AD"]:
        msg = Settings.FromString(read_value(name))
        print(f"== {name}")
        print(text_format.MessageToString(msg))


if __name__ == "__main__":
    main()
