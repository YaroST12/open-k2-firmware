# The Ripple scope: what other oscilloscopes do and what fits the K2

Updated 2026-12-22: first version.

> **Status (2026-12-22):** built in `src/core/ripple.cpp` and `src/ui/ui_ripple.cpp`, with ports in `tools/web/k2scope.js` and
> `tools/ripple_scope.py`. Host-tested, not verified on hardware. The PA1 to VBUS factor is not measured.

The input is one DMA capture of pin PA1, which sees VBUS through a coupling capacitor: 512 samples of 12 bits, at 1.07 MS/s
(0.48 ms long) down to 60 kS/s (8.6 ms). The plot is 204 x 192 or 236 x 160 pixels, without a framebuffer.

## What applies

- **Draw the line, not the points.** A column that holds only the extremes of its samples leaves gaps on steep edges. First,
  last, smallest and largest sample per column give the exact line ([M4, VLDB 2014][m4]). The K2 also places the line where it
  crosses each column border, which covers both many samples per pixel and fewer than one.
- **Never drop a sample.** Peak detect keeps the extremes of each interval, so a narrow pulse stays visible at a slow time base
  ([Rigol manual][rigol]). Every sample of the shown window lies in its column's span here.
- **Trigger with two thresholds.** The signal arms below one level and fires above another, so noise on an edge gives one trigger
  ([Pico, triggers][ptrig]). The K2's swing follows the RMS, so a spike does not desensitise it. The crossing is placed between
  two samples, which removes a jitter of up to one sample (2 pixels at 25 us/div).
- **Hold-off for bursts.** A scope ignores triggers for a set time to hold a modulated signal still ([Rigol manual][rigol]). The
  K2 has no knob: the edge that ends a quiet time of 2.5 periods wins. A charger in burst mode at light load gives such a signal
  ([TI SLYT358][slyt358]).
- **Median period.** Counting cycles over the screen misleads when the signal fills part of it ([Pico, frequency][pfreq]). The
  frequency is the mean of the periods near the median one.
- **1-2-5 steps and a settled scale.** The mV/div grows at once, and shrinks only when the half-second window closes with a fifth
  to spare. The grid is dotted and darker than the trace.
- **Persistence shows rare events** ([Pico, persistence][ppers]; infinite persistence in the [Rigol manual][rigol]). The Envelope
  row keeps every row the trace has covered in dark green. It costs two bytes per three columns and has no intensity grades.
- **Peak to peak is the figure to print** ([TI SLVA630A][slva630]). It covers 500 ms of captures, because one 0.48 ms look can fall
  between two bursts.

## What does not apply

- **Switching ripple above about 500 kHz.** Half the sample rate is 536 kHz. A faster ripple folds down to a false frequency. The
  notes in the K2's settings and on the web page say so.
- **Edge noise.** It needs 200 MHz or more and a coaxial or tip-and-barrel probe ([TI SLYT740][slyt740]).
- **sin(x)/x interpolation.** It rings on steps that hold more than the sampled band ([ringing][ring]). No filter in front of PA1 is
  known, so straight lines are the honest choice. At 100 kHz there are 10.7 samples per period.
- **FFT.** The median period answers "how fast" for one dominant ripple. A 512-point FFT with a window would cost flash, RAM and
  time for a spectrum that 240 pixels show badly.
- **Averaging.** It hides the spikes this page is for.
- **Roll mode (200 ms/div and slower).** PA1 has no DC and the coupling removes slow changes. Slow scales need the VBUS meter chip
  (ROADMAP, "Ripple viewer").

## A slow capture lies about a fast ripple

At 60 kS/s a 100 kHz ripple reads as a few kHz. So a slow time base also takes one look at the fastest rate per half second. When
that look saw a frequency, it counts. When it saw none, a frequency above 4.2 kHz from the slow capture is not printed.

[m4]: https://www.vldb.org/pvldb/vol7/p797-jugel.pdf
[rigol]: https://www.batronix.com/files/Rigol/Oszilloskope/_DS&MSO1000Z/MSO_DS1000Z_UserGuide_EN.pdf
[ptrig]: https://www.picotech.com/library/knowledge-bases/oscilloscopes/advanced-digital-triggers
[pfreq]: https://www.picotech.com/library/knowledge-bases/oscilloscopes/a-guide-to-frequency-and-cycle-time-measurement-in-picoscope-7
[ppers]: https://www.picotech.com/library/knowledge-bases/oscilloscopes/digital-persistence-modes
[slyt740]: https://www.ti.com/lit/an/slyt740/slyt740.pdf
[slyt358]: https://www.ti.com/lit/an/slyt358/slyt358.pdf
[slva630]: https://www.ti.com/lit/an/slva630a/slva630a.pdf
[ring]: https://en.wikipedia.org/wiki/Ringing_artifacts
