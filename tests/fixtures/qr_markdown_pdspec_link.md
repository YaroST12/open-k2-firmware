**PD Spec** · done · 24 pass, 7 FAIL, 15 skip, 1 unverified · score 364 (0 = ideal) · source rev 3.2 · cable EPR 50V 5A (5A, 50V) · families all · link 1s

| Family            | Pass | Fail | Skip | Note | Penalty | Worst finding              |
| ----------------- | ---: | ---: | ---: | ---: | ------: | -------------------------- |
| Offers and power  |    1 |    1 |    2 |    0 |       3 | Fixed per PDP: no 0V fixed |
| Fixed timing      |    3 |    1 |    1 |    0 |      24 | Rise time: 7.0ms           |
| Fixed levels      |    3 |    0 |    0 |    0 |       0 | -                          |
| PPS               |    4 |    2 |    2 |    0 |      78 | PPS transient: -30.0ms     |
| AVS               |    5 |    1 |    1 |    0 |      64 | AVS tracking: 2.10V        |
| EPR AVS           |    0 |    0 |    7 |    0 |       0 | -                          |
| Resets and detach |    5 |    2 |    1 |    0 |     195 | HR off time: 245ms         |
| Timeouts          |    1 |    0 |    1 |    0 |       0 | -                          |
| Protocol answers  |    2 |    0 |    0 |    0 |       0 | -                          |

| Caps family | Fail | Note | Worst finding              |
| ----------- | ---: | ---: | -------------------------- |
| Caps order  |    0 |    0 | -                          |
| Caps R2.0   |    1 |    0 | Fixed per PDP: no 0V fixed |
| Caps R3.0   |    0 |    0 | -                          |
| Caps R3.1   |    0 |    0 | -                          |
| Caps R3.2   |    0 |    2 | -                          |
| Caps R3.3   |    0 |    0 | -                          |

| Family            | Key | Check         | Verdict    | Worst                         | Limit             |   n | Fails | Penalty | Note                       |
| ----------------- | --- | ------------- | ---------- | ----------------------------- | ----------------- | --: | ----: | ------: | -------------------------- |
| Offers and power  | C10 | PDO order     | pass       | in order                      | later rules: note |   1 |     0 |         |                            |
| Offers and power  | C20 | Fixed per PDP | FAIL       | no 0V fixed                   | PDP 205W, no SCE  |   4 |     1 |       3 | at the source              |
| Offers and power  | C30 | AVS per PDP   | unverified | max V want 0V                 | PDP 204W, no SCE  |   7 |     0 |         |                            |
| Fixed timing      | T20 | PS_RDY time   | pass       | 4.2ms                         | <= 8.6ms          |  19 |     0 |         |                            |
| Fixed timing      | T30 | VBUS start    | pass       | 4.9ms                         | >= -5.7ms         |  22 |     0 |         |                            |
| Fixed timing      | T40 | Rise time     | FAIL       | 7.0ms                         | <= 9.0ms          |  31 |    12 |      24 | at PDO 2 to 10             |
| Fixed timing      | T50 | Fall time     | pass       | 7.7ms                         | <= 9.1ms          |  34 |     0 |         |                            |
| Fixed levels      | F10 | Accuracy      | pass       | 0.91V                         | -0.63V .. 0.93V   |  40 |     0 |         |                            |
| Fixed levels      | F20 | Overshoot     | pass       | not seen                      | -0.62V .. 0.92V   |  37 |     0 |         |                            |
| Fixed levels      | F30 | PS_RDY low    | pass       | 0.63V                         | >= -0.59V         |  28 |     0 |         |                            |
| PPS               | P10 | PPS accuracy  | FAIL       | 1.05V                         | -0.65V .. 0.95V   |  46 |    17 |      34 | at APDO 2 20mV up to 1.5V  |
| PPS               | P40 | PPS tracking  | pass       | 1.61V                         | <= 1.03V          |  70 |     0 |         |                            |
| PPS               | P50 | PPS in band   | pass       | 11.9ms                        | <= 9.7ms          |  52 |     0 |         |                            |
| PPS               | P70 | PPS settle    | pass       | 11.2ms                        | <= 9.6ms          |  49 |     0 |         |                            |
| PPS               | P80 | PPS overshoot | pass       | 1.33V                         | -0.69V .. 0.99V   |  58 |     0 |         |                            |
| PPS               | P90 | PPS transient | FAIL       | -30.0ms                       | <= 10.0ms         |  61 |    22 |      44 | at APDO 2 20mV up to 2.0V  |
| AVS               | A30 | AVS monotonic | pass       | 1.68V                         | >= -0.74V         |  73 |     0 |         |                            |
| AVS               | A40 | AVS tracking  | FAIL       | 2.10V                         | <= 1.10V          |  91 |    32 |      64 | at APDO 2 100mV up to 3.0V |
| AVS               | A50 | AVS in band   | pass       | 18.2ms                        | <= 10.6ms         |  79 |     0 |         |                            |
| AVS               | A60 | AVS PS_RDY    | pass       | 18.9ms                        | <= 10.7ms         |  82 |     0 |         |                            |
| AVS               | A80 | AVS overshoot | pass       | 1.96V                         | -0.78V .. 1.08V   |  85 |     0 |         |                            |
| AVS               | A90 | AVS transient | pass       | 20.3ms                        | <= 10.9ms         |  88 |     0 |         |                            |
| Resets and detach | R10 | Source reset  | pass       | 231                           | <= 113            | 100 |     0 |         |                            |
| Resets and detach | R20 | HR to 0 V     | pass       | 238ms                         | <= 114ms          | 103 |     0 |         |                            |
| Resets and detach | R30 | HR off time   | FAIL       | 245ms                         | -85ms .. 115ms    | 106 |    37 |     111 | at PDO 2                   |
| Resets and detach | R50 | HR caps       | pass       | 259ms                         | <= 117ms          | 112 |     0 |         |                            |
| Resets and detach | R60 | Detach to 0 V | pass       | 266ms                         | <= 118ms          | 115 |     0 |         |                            |
| Resets and detach | R70 | Re-attach     | pass       | 273ms                         | <= 119ms          | 118 |     0 |         |                            |
| Resets and detach | R80 | Reattach caps | FAIL       | 280ms                         | <= 120ms          | 121 |    42 |      84 | at PDO 2                   |
| Timeouts          | K20 | EPR timeout   | pass       | 224ms                         | -82ms .. 112ms    |  97 |     0 |         |                            |
| Protocol answers  | X10 | PPS_Status    | pass       | Not_Supported, no answer, OMF | <= 101            |  64 |     0 |         |                            |
| Protocol answers  | X20 | PPS_Status t  | pass       | 15.4ms                        | <= 10.2ms         |  67 |     0 |         |                            |
