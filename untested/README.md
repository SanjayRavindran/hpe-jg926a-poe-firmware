# Untested / Experimental Firmware

> [!CAUTION]
> Everything in `untested/` has **only** been verified offline in host ASan/UBSan unit tests and Unicorn Cortex-M0 hardware simulations. **None of the firmware here has been flashed to or tested on live HPE JG926A silicon.**

## Contents

- [`poe-ldrom-m0516/`](poe-ldrom-m0516/) — Clean-room ISO C23 replacement for the `4 KiB` Nuvoton `M0516LDE` `LDROM v17.1` UART1 IAP bootloader (`2,700 / 4,096 B`, SHA-256 `c32b07ab...`, `8/8` host tests, `8/8` Unicorn differential PASS).
  - **Recovery Requirement:** UART1 (`poe_tool`) cannot erase or program `LDROM` (`FMC_ISPCON.LDUEN = 0`). Do **not** overwrite live `LDROM` (`0x00100000..0x00100FFF`) without an external **`Nu-Link` SWD ICP programmer** (`P4.6`/`P4.7`/`nRST`/`3.3 V`/`GND`) wired and verified to read `SYS_PDID = 0x30005A00` and your backed-up `LDROM v17.1` (`f327f893...`). Never self-flash `LDROM` from `APROM` without SWD attached.
