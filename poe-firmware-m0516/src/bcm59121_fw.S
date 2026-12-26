    .syntax unified
    .cpu cortex-m0
    .thumb
    .section .rodata.bcm59121_fw, "a", %progbits
    .align 4
    .global bcm59121_fw_payload
bcm59121_fw_payload:
    .incbin "blobs/bcm59121_b0_payload_15872.bin"
    .size bcm59121_fw_payload, . - bcm59121_fw_payload
