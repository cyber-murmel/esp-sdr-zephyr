### Debugging

#### JTAG on an image that owns OTG

- On a running app, `usj` takes the USB device off the bus and selects the USB-Serial-JTAG.
- The host sees the app go and the USB-Serial-JTAG come, and OpenOCD and esptool work until the next boot of the app.
- On a hung one, a shutdown handler (or a `PRE_KERNEL_1` hook in a diagnostic build) hands the PHY over at the next restart. It clears the two PHY select bits ([Test boot and revert](#test-boot-and-revert)).
- The host sees no disconnect then. A `USBDEVFS_RESET` ioctl on the port's `/dev/bus/usb` node makes it enumerate.

#### Resets without a crash record

A reset with no crash record (`multiapp crash`, `link status`) is the TG0 watchdog's first stage: a CPU wedged with interrupts masked.

#### Stack sizes

- With `CONFIG_INIT_STACKS`, run `kernel thread stacks` after exercising every path.
- A measured peak up to 85 % of the size is enough margin.
- An overflowing shell stack shows as 100 % on the logging stack below it.
- Xtensa frame sizes are in the disassembly as `entry a1, N`.
