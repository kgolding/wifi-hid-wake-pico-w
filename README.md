# PICO PI - WiFi to USB Wake up

This project uses a PICO W to wake up a PC by send it a "WAKE" packet to TCP/IP port 9888. When it recieved the "WAKE" packet it will send a USB Wake command. The PICO should be plugged into the PC when the PC is put to sleep.

## Building

1. `git clone https://github.com/raspberrypi/pico-sdk.git --branch master`
2. Edit main.c and set your WIFI SSID/Password
3. `make buildit`
4. Copy the build/*.uf2 file to the PICO
