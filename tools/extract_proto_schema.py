"""Print the protobuf schema embedded in RZTHXHPAPO.dll as .proto-like text.

Protobuf C++ code embeds each .proto file as a serialized FileDescriptorProto.
This finds the one named by FILE_NAME and decodes just the parts we need
(messages, fields, enums) without depending on the protobuf package.
"""
import struct
import sys

DLL = r"C:\Windows\System32\RZTHXHPAPO.dll"
FILE_NAME = b"22AD/hp_22AD.proto"

TYPES = {1: "double", 2: "float", 3: "int64", 4: "uint64", 5: "int32", 8: "bool",
         9: "string", 11: "message", 12: "bytes", 13: "uint32", 14: "enum",
         17: "sint32", 18: "sint64"}
LABELS = {1: "optional", 2: "required", 3: "repeated"}


def varint(buf, i):
    shift = val = 0
    while True:
        b = buf[i]
        i += 1
        val |= (b & 0x7F) << shift
        if not b & 0x80:
            return val, i
        shift += 7


def fields(buf):
    """Yield (field_number, value) pairs; value is int or bytes."""
    i = 0
    while i < len(buf):
        key, i = varint(buf, i)
        num, wire = key >> 3, key & 7
        if wire == 0:
            val, i = varint(buf, i)
        elif wire == 2:
            n, i = varint(buf, i)
            val = buf[i:i + n]
            i += n
        elif wire == 5:
            val = struct.unpack_from("<I", buf, i)[0]
            i += 4
        elif wire == 1:
            val = struct.unpack_from("<Q", buf, i)[0]
            i += 8
        else:
            raise ValueError(f"bad wire type {wire}")
        yield num, val


def descriptor_bytes(data):
    """Return the serialized FileDescriptorProto that starts with FILE_NAME."""
    start = data.index(b"\x0a" + bytes([len(FILE_NAME)]) + FILE_NAME)
    # Walk top-level fields while they are valid FileDescriptorProto fields.
    i = start
    while True:
        try:
            key, j = varint(data, i)
        except IndexError:
            break
        num, wire = key >> 3, key & 7
        if not 1 <= num <= 14 or wire not in (0, 2):
            break
        if wire == 0:
            _, j = varint(data, j)
        else:
            n, j = varint(data, j)
            j += n
        i = j
    return data[start:i]


def print_enum(buf, pad):
    name = next(v for n, v in fields(buf) if n == 1).decode()
    print(f"{pad}enum {name} {{")
    for n, v in fields(buf):
        if n == 2:
            d = dict(fields(v))
            print(f"{pad}  {d[1].decode()} = {d.get(2, 0)};")
    print(f"{pad}}}")


def print_message(buf, pad=""):
    name = next(v for n, v in fields(buf) if n == 1).decode()
    print(f"{pad}message {name} {{")
    for n, v in fields(buf):
        if n == 2:  # field
            d = dict(fields(v))
            ftype = d[6].decode().lstrip(".").split(".")[-1] if 6 in d else TYPES.get(d.get(5), d.get(5))
            label = LABELS.get(d.get(4), "")
            print(f"{pad}  {label} {ftype} {d[1].decode()} = {d[3]};")
        elif n == 3:  # nested message
            print_message(v, pad + "  ")
        elif n == 4:  # nested enum
            print_enum(v, pad + "  ")
    print(f"{pad}}}")


def main():
    data = open(sys.argv[1] if len(sys.argv) > 1 else DLL, "rb").read()
    desc = descriptor_bytes(data)
    for n, v in fields(desc):
        if n == 1:
            print(f"// file: {v.decode()}")
        elif n == 2:
            print(f"package {v.decode()};")
        elif n == 4:
            print_message(v)
        elif n == 5:
            print_enum(v, "")


if __name__ == "__main__":
    main()
