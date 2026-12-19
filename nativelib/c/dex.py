#!/usr/bin/env python3
"""The native methods an app declares, read from its DEX files: what a translated library's natives must be
callable as (their JNI signatures), and what its exported Java_* functions are named.

    dex.py app.apk|classes.dex...      prints "static|instance class method descriptor" per native method

Only the parts of the DEX format that lead to method declarations are read: strings, types, prototypes,
method ids, class definitions and their class_data.
"""
import struct
import sys
import zipfile

ACC_STATIC, ACC_NATIVE = 0x8, 0x100


def uleb(b, p):
    r = s = 0
    while True:
        x = b[p]
        p += 1
        r |= (x & 0x7F) << s
        s += 7
        if x < 0x80:
            return r, p


def natives(dex):
    """Yields (is_static, class 'a/b/C', method name, descriptor '(..)..') for each native method."""
    if dex[:3] != b"dex":
        raise ValueError("not a DEX file")
    (str_n, str_off, type_n, type_off, proto_n, proto_off, _fn, _fo, meth_n, meth_off, cls_n,
     cls_off) = struct.unpack_from("<12I", dex, 0x38)
    strs = {}

    def string(i):
        if i not in strs:
            p = struct.unpack_from("<I", dex, str_off + 4 * i)[0]
            _, p = uleb(dex, p)  # length in UTF-16 units
            e = dex.index(b"\0", p)
            strs[i] = dex[p:e].decode("utf-8", "replace")  # MUTF-8: identical for what JNI names use
        return strs[i]

    def type_name(i):
        return string(struct.unpack_from("<I", dex, type_off + 4 * i)[0])

    def proto(i):
        _shorty, ret, params = struct.unpack_from("<3I", dex, proto_off + 12 * i)
        args = ""
        if params:
            n = struct.unpack_from("<I", dex, params)[0]
            args = "".join(type_name(t) for t in struct.unpack_from("<%dH" % n, dex, params + 4))
        return "(%s)%s" % (args, type_name(ret))

    for c in range(cls_n):
        cls_idx, _acc, _sup, _ifs, _src, _ann, data, _sv = struct.unpack_from("<8I", dex, cls_off + 32 * c)
        if not data:
            continue
        p = data
        sf, p = uleb(dex, p)
        inf, p = uleb(dex, p)
        dm, p = uleb(dex, p)
        vm, p = uleb(dex, p)
        for _ in range(2 * (sf + inf)):
            _, p = uleb(dex, p)
        for count in (dm, vm):
            idx = 0
            for _ in range(count):
                d, p = uleb(dex, p)
                acc, p = uleb(dex, p)
                _code, p = uleb(dex, p)
                idx += d
                if acc & ACC_NATIVE:
                    m_cls, m_proto, m_name = struct.unpack_from("<HHI", dex, meth_off + 8 * idx)
                    cname = type_name(m_cls)[1:-1]
                    yield bool(acc & ACC_STATIC), cname, string(m_name), proto(m_proto)


def dex_files(paths):
    """The DEX images in the given APKs (classes*.dex) and DEX files."""
    for path in paths:
        if zipfile.is_zipfile(path):
            with zipfile.ZipFile(path) as z:
                for n in sorted(z.namelist()):
                    if n.startswith("classes") and n.endswith(".dex"):
                        yield z.read(n)
        else:
            with open(path, "rb") as f:
                yield f.read()


def app_natives(paths):
    seen = set()
    for dex in dex_files(paths):
        for n in natives(dex):
            if n not in seen:
                seen.add(n)
                yield n


def mangle(s):
    """JNI's escaping of a class or method name, or of an argument descriptor."""
    out = []
    for ch in s:
        if ch == "/":
            out.append("_")
        elif ch == "_":
            out.append("_1")
        elif ch == ";":
            out.append("_2")
        elif ch == "[":
            out.append("_3")
        elif ch.isascii() and ch.isalnum():
            out.append(ch)
        else:
            out.append("_0%04x" % ord(ch))
    return "".join(out)


def jni_names(cls, name, desc):
    """The short and the long (overload) symbol names the JVM looks up for a native method."""
    short = "Java_%s_%s" % (mangle(cls), mangle(name))
    return short, short + "__" + mangle(desc[1:desc.index(")")])


if __name__ == "__main__":
    for st, cls, name, desc in app_natives(sys.argv[1:]):
        print("static" if st else "instance", cls, name, desc)
