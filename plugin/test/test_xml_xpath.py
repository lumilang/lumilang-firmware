#!/usr/bin/env python3
"""xml_stream's paths mean what XPath means: every path it takes gives, on every document here, what libxml2's XPath 1.0 gives
(the string-value of each node, in document order). @req PLG-121
    test_xml_xpath.py <xml_stream built as a shared library>"""
import ctypes as c
import ctypes.util
import pathlib
import random
import sys

FIXTURES = pathlib.Path(__file__).resolve().parent.parent / "host" / "fixtures" / "sonos-remote"

xml = c.CDLL(ctypes.util.find_library("xml2") or "libxml2.so.2")
for name, result, arguments in (
        ("xmlReadMemory", c.c_void_p, [c.c_char_p, c.c_int, c.c_char_p, c.c_char_p, c.c_int]),
        ("xmlXPathNewContext", c.c_void_p, [c.c_void_p]), ("xmlXPathEvalExpression", c.c_void_p, [c.c_char_p, c.c_void_p]),
        ("xmlNodeGetContent", c.c_void_p, [c.c_void_p])):
    getattr(xml, name).restype, getattr(xml, name).argtypes = result, arguments


class NodeSet(c.Structure):
    _fields_ = [("count", c.c_int), ("max", c.c_int), ("nodes", c.POINTER(c.c_void_p))]


class Result(c.Structure):   # xmlXPathObject's first two members
    _fields_ = [("type", c.c_int), ("nodes", c.POINTER(NodeSet))]


def xpath(document, path):
    tree = xml.xmlReadMemory(document, len(document), None, None, 0)
    assert tree, document
    found = xml.xmlXPathEvalExpression(path.encode(), xml.xmlXPathNewContext(tree))
    assert found, f"libxml2 does not take {path}"
    nodes = c.cast(found, c.POINTER(Result)).contents.nodes
    if not nodes:
        return []
    return [c.string_at(xml.xmlNodeGetContent(nodes.contents.nodes[i])) for i in range(nodes.contents.count)]


VALUE = c.CFUNCTYPE(None, c.c_void_p, c.c_size_t, c.c_void_p, c.c_size_t, c.c_bool)
reader = c.CDLL(sys.argv[1])
reader.xml_stream_open.restype = c.c_void_p
reader.xml_stream_open.argtypes = [c.POINTER(c.c_char_p), c.c_size_t, c.c_void_p, c.c_size_t, VALUE, c.c_void_p]
reader.xml_stream_feed.argtypes = [c.c_void_p, c.c_char_p, c.c_size_t]
reader.xml_stream_feed.restype = reader.xml_stream_end.restype = c.c_bool
reader.xml_stream_end.argtypes = reader.xml_stream_close.argtypes = [c.c_void_p]


def ours(document, paths, piece):
    found = [[] for _ in paths]

    def value(_, index, data, length, truncated):
        assert not truncated
        found[index].append(c.string_at(data, length))

    scratch, call = c.create_string_buffer(60000), VALUE(value)
    texts = (c.c_char_p * len(paths))(*[path.encode() for path in paths])
    stream = reader.xml_stream_open(texts, len(paths), scratch, len(scratch), call, None)
    assert stream, f"refused: {paths}"
    for at in range(0, len(document), piece):
        assert reader.xml_stream_feed(stream, document[at:at + piece], len(document[at:at + piece])), document
    assert reader.xml_stream_end(stream), document
    reader.xml_stream_close(stream)
    return found


NAMES = ["a", "b", "item", "d-e", "x.y", "\u00e9"]


def element(chance, depth):
    """A random element, with the namespaces, references and markup that change what a path selects or a value holds."""
    prefix = chance.choice(["", "", "", "p:", "q:"])
    name = prefix + chance.choice(NAMES)
    attributes = [f'{key}="{chance.choice(["", "1", "two words", "&lt;&amp;", "&#228;", "a>b"])}"'
                  for key in chance.sample(["id", "a", "p:id", "xml:lang"], chance.randrange(3))]
    if chance.random() < 0.25:
        attributes.insert(chance.randrange(len(attributes) + 1), f'xmlns="{chance.choice(["", "urn:d"])}"')
    if depth == 0:
        attributes += ['xmlns:p="urn:p"', 'xmlns:q="urn:q"']
    content = []
    for _ in range(chance.randrange(4)):
        kind = chance.randrange(9)
        if kind < 4 and depth < 4:
            content.append(element(chance, depth + 1))
        else:
            content.append(chance.choice(["text", " ", "\n  ", "&lt;&#x1F600;", "<![CDATA[<&>]]>", "<!-- c -->", "<?pi x?>", "\r\n", "\u00fc"]))
    start = " ".join([name, *attributes])
    return f"<{start}>{''.join(content)}</{name}>" if content else f"<{start}/>"


def step(chance):
    name = chance.choice(NAMES)
    return chance.choice([name, name, "*", f"*[local-name()='{name}']", f'*[local-name()="{name}"]'])


def paths_for(chance):
    paths = ["/*", "/*/*", "/*/*/*", "/*/@id", "/*/*/@id", "/a/@xmlns", "/*/@p"]
    while len(paths) < 32:
        path = "".join("/" + step(chance) for _ in range(chance.randrange(1, 5)))
        if path.startswith("/\u00e9"):   # libxml2 (2.9) does not parse a non-ASCII name right after the first /
            continue
        paths.append(path + chance.choice(["", "", "", "/@id", "/@a"]))
    return paths


def compare(document, paths, piece):
    got = ours(document, paths, piece)
    for path, values in zip(paths, got):
        real = xpath(document, path)
        assert values == real, f"{path} on {document!r}: {values} where XPath gives {real}"
    return sum(map(len, got))


def main():
    values = documents = 0
    for file in sorted(FIXTURES.glob("*.xml")):
        document = file.read_bytes()
        names = ["Envelope", "Body", "root", "device", "serviceList", "service", "controlURL", "roomName", "UDN"]
        paths = ["/*", "/*/*", "/*/*/*", "/*/*/*/*", "/*/*/*/*/*", "/root/device/roomName",
                 *[f"/*[local-name()='{a}']/*[local-name()='{b}']" for a, b in zip(names, names[1:])]]
        values += compare(document, paths, 7)
        documents += 1
    chance = random.Random(1)
    for _ in range(3000):
        document = element(chance, 0).encode()
        values += compare(document, paths_for(chance), chance.choice([1, 3, 64, 4096]))
        documents += 1
    assert values > 5000, f"only {values} values compared; the generator selects too little"
    print(f"xml xpath: {documents} documents, {values} values as libxml2 gives them")


if __name__ == "__main__":
    main()
