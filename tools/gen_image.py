"""Write the flat memory image and the import table. usage: gen_image.py exe out_dir"""
import sys
from pe import PE
pe, out = PE(sys.argv[1]), sys.argv[2]
open(out + '/image.bin', 'wb').write(pe.image)
imp = sorted(pe.imports.items())
lo, hi = pe.sections['.text']
tls = [pe.u32(pe.base + pe.dirs[9][0] + 4 * k) for k in range(5)]
open(out + '/c/imports.c', 'w').write(
    '#include "runtime.h"\nImportEntry rt_imports[] = {\n' + ''.join('{"%s", 0x%x},\n' % (n, a) for a, n in imp) +
    '};\nconst unsigned rt_import_count = %d;\n' % len(imp) +
    'const uint32_t rt_entry = 0x%x, rt_text_lo = 0x%x, rt_text_hi = 0x%x, rt_image_size = 0x%x;\n' % (pe.entry, lo, hi, pe.image_size) +
    'const uint32_t rt_tls_dir[5] = {%s};\n' % ', '.join(hex(x) for x in tls))
print('image %d bytes, %d imports' % (len(pe.image), len(imp)))
