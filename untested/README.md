# Untested / Experimental Firmware

> [!CAUTION]
> Everything in `untested/` has **only** been verified offline in host ASan/UBSan unit tests and Unicorn Cortex-M0 hardware simulations. **None of the firmware here has been flashed to or tested on live HPE JG926A silicon.**

## Contents

- [`poe-ldrom-m0516/`](poe-ldrom-m0516/) — Clean-room ISO C23 replacement for the `4 KiB` Nuvoton `M0516LDE` `LDROM v17.1` UART1 IAP bootloader (`2,160 / 4,096 B`, `7/7` host tests, `8/8` Unicorn differential PASS).
  - **Recovery Requirement:** Do **not** overwrite live `LDROM` (`0x00100000..0x00100FFF`) without an external SWD programmer (`Nu-Link`) wired and tested for bare-metal recovery.
