#!/bin/bash
mkdir -p workload
cd workload

# Small (~1KB), ordinary short lines (60-80 bytes)
python3 -c "
for i in range(15):
    print('x'*70)
" > small.txt

# Medium (~30KB), ordinary short lines
python3 -c "
for i in range(430):
    print('y'*70)
" > medium.txt

# Large (~150KB), ordinary short lines
python3 -c "
for i in range(2140):
    print('z'*70)
" > large.txt

# Large file with long lines (>Q, Q=4096) to trigger drr differences
python3 -c "
for i in range(30):
    print('L'*5000)
" > large_longlines.txt

ls -la