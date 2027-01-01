#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Show what the RG Vita Pro's charge screen measured.

  charge-log.py FILE     the variable ChargeScreenLog
                         {7d3a1c52-4be9-4f0e-9a61-2c8e55d013a7}, as bytes or
                         as hex text ("-" reads standard input)

The layout is in Platform/Anbernic/VitaPro/Drivers/ChargeScreenDxe/ChargeLog.h.
"""
import re
import struct
import sys

SAVINGS = ((0x01, 'cpu'), (0x02, 'gpu'), (0x04, 'decoder'), (0x08, 'clocks'), (0x10, 'scanout'))


def names(bits):
    return '+'.join(n for b, n in SAVINGS if bits & b) or 'none'


def main():
    if len(sys.argv) != 2 or sys.argv[1] in ('-h', '--help'):
        sys.exit(__doc__)
    data = sys.stdin.buffer.read() if sys.argv[1] == '-' else open(sys.argv[1], 'rb').read()
    if data[:4] != b'CSL1':
        text = re.sub(rb'0x|[^0-9A-Fa-f]', b'', data)
        data = bytes.fromhex(text[:len(text) // 2 * 2].decode())
    if data[:4] != b'CSL1':
        sys.exit('this is not a ChargeScreenLog')
    seconds, count, wanted, failed = struct.unpack_from('<HHBB', data, 4)
    print(f'{count} lines, one every {seconds} s; savings asked for: {names(wanted)}'
          f'{", compared with none" if wanted & 0x80 else ""}; not taken back: {names(failed)}')
    print('  min  charge  battery            into it   temp   input limit      screen  savings')
    power, since, last = {}, 0, None
    for i in range(min(count, (len(data) - 12) // 14)):
        charge, mv, ma, temp, limit, contract, flags, savings = struct.unpack_from('<HHhhHHBB', data, 12 + 14 * i)
        minute = (i + 1) * seconds / 60
        if not mv:
            print(f'{minute:5.0f}  no reading')
            continue
        mw = mv * ma / 1000
        at = '=' if flags & 0x20 else 'v' if flags & 0x40 else ' '
        state = 'full' if flags & 4 else 'charging' if flags & 2 else 'idle'
        print(f'{minute:5.0f}  {charge / 100:5.1f}%  {mv / 1000:.3f} V {ma:5d} mA  {mw / 1000:5.2f} W  '
              f'{temp / 10 * 9 / 5 + 32:4.0f} F  {(contract or 5000) / 1000:.0f} V {limit:4d} mA {at}  '
              f'{"lit " if flags & 8 else "dark"}  {names(savings)}, {state}')
        if savings != last:
            since, last = minute - seconds / 60, savings
        # Below 75 % and at the input limit the battery gets what the Vita
        # leaves. The gauge is up to 2 minutes behind a change.
        if charge < 7500 and flags & 0x60 and not flags & 8 and minute - since > 3:
            power.setdefault(savings, []).append(mw)
    for savings, values in sorted(power.items()):
        print(f'mean under 75 %, held by the charger, dark, {names(savings)}: '
              f'{sum(values) / len(values) / 1000:.2f} W into the battery ({len(values)} lines)')
    print('"=" the input limit holds the charge back, "v" the charger\'s voltage sags')


if __name__ == '__main__':
    main()
