# Bundled DSCope U2P20 FPGA bitstream

`DSCopeU2P20.bin` is the vendor FPGA configuration bitstream required by the
DSCope U2P20 after every USB power cycle / replug (`HW_STATUS.FPGA_DONE == 0`).
The USB device firmware itself stays on the oscilloscope; only the volatile
FPGA bitstream needs to be reloaded.

- File: `DSCopeU2P20.bin`
- Size: 341,436 bytes
- SHA-256: `0934e074a0fa81e38f10db59bb8a2f77766c0c3b399ee444ccdc0b9c5bd86d58`
- Source: local DSView resource `DSView/res/DSCopeU2P20.bin`

SmoothView locates the bitstream automatically (`--bitstream` overrides the
search order). It is only programmed into the FPGA when `FPGA_DONE` reports an
unconfigured device; SmoothView never writes the device's USB firmware or
EEPROM/NVM.
