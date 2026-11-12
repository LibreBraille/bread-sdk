"""Fail if the ARM library needs symbol versions newer than the firmware's
glibc 2.26 / libstdc++ 6.0.24 (GLIBCXX_3.4.24, CXXABI_1.3.11)."""
import re
import sys

LIMITS = {'GLIBC': (2, 26), 'GLIBCXX': (3, 4, 24), 'CXXABI': (1, 3, 11), 'GCC': (7, 0, 0)}
text = open(sys.argv[1]).read()
bad = []
for family, version in set(re.findall(r'\b(GLIBCXX|GLIBC|CXXABI|GCC)_([0-9.]+)', text)):
    parts = tuple(int(p) for p in version.split('.'))
    if parts > LIMITS[family]:
        bad.append(f'{family}_{version}')
if bad:
    sys.exit('requires newer runtime symbols: ' + ', '.join(sorted(bad)))
print('symbol versions within firmware runtime')
