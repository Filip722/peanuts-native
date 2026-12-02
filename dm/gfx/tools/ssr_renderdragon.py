# The renderdragon shader reader. See shader_readers.py for the scan contract.

MAGICS = ((0, bytes.fromhex('1ada110a00000000')),)
JOB = None


def scan(ss, path, rel, head, args, found, trees):
    with ss.open(path, 'rb') as f:
        found.extend(ss.renderdragon_nvn_material(f.read(), '/' + rel))
    return rel, ss.uniq_keys(found), ss.var_pairs(found), trees
