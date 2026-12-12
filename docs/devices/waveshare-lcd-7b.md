<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="../screenshots/devices/lcd-paper-20261211.png">
    <img src="../screenshots/devices/lcd-ink-20261211.png" width="400" alt="Waveshare ESP32-P4 touch LCD board">
  </picture>
</p>

<h1 align="center">Waveshare ESP32-P4-WIFI6-Touch-LCD-7B</h1>

<p align="center">
  <strong>7" 1024 x 600 touch · ESP32-P4 · ESP32-C6 · 32 MB flash</strong><br>
  The standard LakeShark screen on a 7" touch panel.
</p>

<p align="center">
  <strong>Flash in browser: <a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7b">P4 v3.x</a> · <a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7bv1">P4 v1.x</a></strong>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=lakeshark#bootlog">Send a boot log</a>
  &nbsp;·&nbsp;
  <a href="../../README.md">Back to LakeShark</a>
</p>

## Editions

<table align="center">
  <thead>
    <tr><th>Board</th><th>Screen</th><th>Status</th><th>Install</th></tr>
  </thead>
  <tbody>
    <tr><td><a href="waveshare-lcd-7b.md"><strong>Touch-LCD-7B</strong></a></td><td>7" 1024 x 600 touch</td><td>Test build</td><td><a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7b">P4 v3.x</a> · <a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7bv1">P4 v1.x</a></td></tr>
    <tr><td><a href="waveshare-lcd-4-3.md"><strong>Touch-LCD-4.3, 4B, Smart 86 Box</strong></a></td><td>4.3" 480 x 800 touch</td><td>Legacy, 2.16.4</td><td><a href="https://terminalbay.com/?m=lakeshark&board=lcd43">Flash</a></td></tr>
  </tbody>
</table>

## Firmware

<table align="center">
  <thead>
    <tr><th>Board</th><th>Firmware</th><th>Install</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>Touch-LCD-7B</strong>, P4 v3.x</td><td>3.4.1-rc2 test build</td><td><a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7b">Flash</a></td></tr>
    <tr><td><strong>Touch-LCD-7B</strong>, P4 v1.x</td><td>3.4.1-rc2 test build</td><td><a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7bv1">Flash</a></td></tr>
  </tbody>
</table>

- Waveshare ships this board with either P4 revision. `esptool --chip esp32p4 chip_id` shows yours; pick the matching image.
- Plug in by the USB-C port marked USB TO UART.
- On first start LakeShark updates the ESP32-C6, which brings up Wi-Fi.
- Updates over Wi-Fi with the **UPDATE** app.
- Not yet supported: audio.
