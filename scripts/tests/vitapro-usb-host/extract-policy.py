# SPDX-License-Identifier: BSD-2-Clause-Patent

"""Compile the production USB policy against the host test's mock I2C bus."""

from pathlib import Path
import sys

source = Path(sys.argv[1]).read_text()
start = source.index("STATIC\nBOOLEAN\nUpdateUsbPowerRegister (")
end = source.index("STATIC\nBOOLEAN\nIsUsbPortVariable (", start)
constants = [line for line in source.splitlines() if line.startswith("#define USB_")]
Path(sys.argv[2]).write_text("\n".join(constants) + "\n\n" + source[start:end])
