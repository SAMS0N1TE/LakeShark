# C calls in an app

An app is linked without a C library. What it calls comes from two places.

**The board** has these, at no cost to the app:

`malloc calloc realloc free`, `memcpy memmove memset memcmp`,
`strlen strnlen strcmp strncmp strcpy strncpy strcat strchr strrchr strstr`,
`snprintf vsnprintf` (with `%f`, `%g`, `%e` and `%lld`), `atoi strtol strtoul strtof`, `abs qsort`,
and for floats `sinf cosf tanf asinf acosf atanf atan2f expf logf powf sqrtf fabsf floorf ceilf roundf fmodf fminf fmaxf hypotf`.

**The app brings these along** (`lib/lap_c.c`). Include the usual header and call them. Only the ones you use
end up in the app, no newer firmware is needed, and a function of your own with the same name wins.

| Header | Calls | Bytes in the app |
| --- | --- | --- |
| `string.h` | `strcspn strspn strpbrk strtok strtok_r strsep strdup strndup strlcpy strlcat strncat stpcpy memchr strcoll` | 10 to 95 each |
| `strings.h` | `strcasecmp strncasecmp ffs` | about 100 |
| `ctype.h` | `isalpha isdigit isspace isupper islower isalnum isxdigit ispunct isprint isgraph iscntrl isblank toupper tolower` | one table, 257 |
| `stdlib.h` | `bsearch atol atoll strtoll strtoull labs llabs div rand srand` | 10 to 500 |
| `stdlib.h` | `atof strtod` | 830 |
| `stdio.h` | `sprintf vsprintf` | 40 |
| `stdio.h` | `sscanf vsscanf` | 2600 with the number readers |
| `time.h` | `gmtime_r` | 550 |
| `math.h`, float | `log2f log10f exp2f cbrtf sinhf coshf tanhf truncf rintf nearbyintf lrintf lroundf modff frexpf ldexpf fdimf` | 10 to 420 |
| `math.h`, double | `floor ceil trunc round lround fmin fmax modf fmod ldexp sqrt hypot` | 90 to 740 |
| compiler | `__builtin_clz __builtin_ctz __builtin_popcount __builtin_ffs` and their `ll` forms | 20 to 80 |
| compiler | 64-bit numbers to and from `float`, `__builtin_powi`, `float` and `double` `_Complex` | 20 to 300 each |

What differs from a PC:

- Text is plain ASCII. `isalpha(0xE9)` is false.
- `strtod` and `atof` are exact up to 15 digits, which covers any position or frequency. Longer numbers can be off
  in the last place. No hexadecimal floats.
- `sscanf` knows `d i u x X o p f e g a c s [ n`, `*`, a width and `hh h l ll j z t`. A number is read to 63 characters.
- `rand` gives the same row after every start. `lap_random()` is the board's real one.
- A float is quick, a double is worked out in software: use `sinf`, `sqrtf` and the other `f` forms in anything
  that runs every frame.

**Not there.** The pack step names each such call with its line and what to write instead, all of them at once:

```
main.c:41:5: error: printf is not there for apps. Use lap_log(...) to the console, lap_put_str(...) on the screen
main.c:58:9: error: sin is not there for apps. Use sinf with a float: the board counts floats in hardware, doubles in software
main.c:63:12: error: fopen is not there for apps. Use lap_file_open, lap_file_read, lap_file_write, lap_file_close
```
