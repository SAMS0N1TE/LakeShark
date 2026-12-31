# JPEG pictures (API 2.19)

The ESP32-P4 has a JPEG codec, and three calls give it to apps.
[CALLS.md](CALLS.md#jpeg-api-219) has the short programs.

| Call | What it does |
|---|---|
| `lap_jpeg_info(jpeg, bytes, &w, &h)` | the picture's size, from its header |
| `lap_jpeg_decode(jpeg, bytes, out, w, h)` | the picture as RGB565, scaled to w x h |
| `lap_jpeg_encode(pixels, w, h, quality, out, cap)` | RGB565 to a JPEG; answers its length |

```c
int w, h;
if (lap_jpeg_info(file, size, &w, &h) == 0) {
    const int out_w = 480, out_h = 480 * h / w;             /* its own shape */
    uint16_t *px = malloc((size_t)out_w * out_h * 2);
    if (px && lap_jpeg_decode(file, size, px, out_w, out_h) == 0) lap_image(0, 0, lap_cols(), lap_rows(), px, out_w, out_h, 1);
}
```

For a large image that changes often, call `lap_cell_px(&cw, &ch)` and
decode to `cols * cw` by `rows * ch` pixels for a rectangle of that many
text cells. When the full rectangle fits on screen, the renderer can copy
native rows directly or transpose short strips on a rotated display.
Keep the RGB565 buffer valid until the next draw and change the
`lap_image` serial whenever its pixels change.

- Ask for the size you need. A 12 megapixel photo is over 4096 pixels wide or
  close to it and takes 24 MB while it is decoded, which the board may not have:
  `LAP_SYS_ELIMIT` says so. That room is not taken from the app's 4 MB.
- Made smaller, each pixel is the mean of those under it. Made larger, pixels
  repeat.
- Progressive pictures answer `LAP_SYS_EUNSUPPORTED`: the chip has no way to read
  them. `lap_jpeg_info` says it first, with the size filled in.
- The turn a phone writes in the EXIF part is not applied.
- `quality` 80 suits a photo. From 90 the colours keep their full sharpness too,
  which a chart or a screenshot needs. Room for `w * h / 2` bytes is plenty at 80.
- The calls wait for the codec, which the screen cast and LAKE TV use as well.
  Decode when a picture is opened, not at every draw.

In the simulator the same checks and scaling run around a software codec: the
same pictures, a file of other bytes, and another speed.
