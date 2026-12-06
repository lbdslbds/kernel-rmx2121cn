"""Read FDT properties in file order and render small synthetic DTS fixtures."""
import json
import struct


def read_fdt(path):
    data = path.read_bytes()
    if len(data) < 40:
        raise ValueError("short FDT header")
    magic, total, off_struct, off_strings, off_reserve, version, _, _, nstrings, nstruct = \
        struct.unpack_from(">10I", data)
    if (magic != 0xd00dfeed or version != 17 or total > len(data)
            or not 40 <= off_reserve <= off_struct <= off_struct + nstruct <= total
            or not 40 <= off_strings <= off_strings + nstrings <= total):
        raise ValueError("unsupported FDT envelope")
    names = data[off_strings:off_strings + nstrings]
    structure = data[off_struct:off_struct + nstruct]
    pos, stack, nodes = 0, [], {}
    ended = False

    def cstring(blob, offset):
        end = blob.index(b"\0", offset)
        return blob[offset:end].decode("ascii"), end + 1

    while pos < len(structure):
        token, = struct.unpack_from(">I", structure, pos)
        pos += 4
        if token == 1:
            name, pos = cstring(structure, pos)
            pos = (pos + 3) & ~3
            if (not stack and (name or nodes)) or (stack and (not name or "/" in name)):
                raise ValueError("malformed FDT node")
            path = stack[-1].rstrip("/") + "/" + name if stack else "/"
            if path in nodes:
                raise ValueError(f"duplicate FDT path {path}")
            nodes[path] = {}
            stack.append(path)
        elif token == 2:
            stack.pop()
        elif token == 3:
            length, name_offset = struct.unpack_from(">II", structure, pos)
            pos += 8
            name, _ = cstring(names, name_offset)
            props = nodes[stack[-1]]
            if pos + length > len(structure) or name in props:
                raise ValueError(f"invalid or duplicate FDT property {stack[-1]}:{name}")
            props[name] = structure[pos:pos + length]
            pos = (pos + length + 3) & ~3
        elif token == 4:
            continue
        elif token == 9:
            ended = True
            break
        else:
            raise ValueError(f"unknown FDT token {token}")
    if not ended or stack or "/" not in nodes:
        raise ValueError("incomplete FDT")
    reservations = []
    while off_reserve + 16 <= off_struct:
        address, size = struct.unpack_from(">QQ", data, off_reserve)
        off_reserve += 16
        if not address and not size:
            return nodes, reservations
        reservations.append((address, size))
    raise ValueError("unterminated FDT memory reserve map")


def children(nodes, path):
    prefix = path.rstrip("/") + "/"
    return [name for name in nodes
            if name.startswith(prefix) and name != path and "/" not in name[len(prefix):]]


def dts(nodes):
    """Render a rooted, ordered map. Fixture values are bytes or explicit strings."""
    lines = ["/dts-v1/;", ""]

    def render(path, depth):
        prefix = "\t" * depth
        lines.append(f"{prefix}{path.rsplit('/', 1)[-1] or '/'} {{")
        for key, value in nodes[path].items():
            prop = prefix + "\t" + key
            if isinstance(value, str):
                lines.append(f"{prop} = {json.dumps(value)};")
            elif value:
                lines.append(f"{prop} = [{value.hex(' ')}];")
            else:
                lines.append(f"{prop};")
        for child in children(nodes, path):
            render(child, depth + 1)
        lines.append(f"{prefix}}};")

    render("/", 0)
    return "\n".join(lines) + "\n"
