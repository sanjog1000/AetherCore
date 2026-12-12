# Critical-path results

Verified 2,160 raw timed samples in 360 complete matched blocks, 15 configurations and two sessions. Session B started 601.003 seconds after A finished. Both sessions used the same executable and frozen inputs. Exact checksums, placements, calibration medians and first-use arithmetic passed.

Per-session ratios below are FIFO divided by candidate. The direction columns apply the prespecified 1.05 and 9-of-12 rule independently in both sessions. Candidate and baseline indicate the repeatable winner.

**Strongest repeatable execution benefit** was supplied on gating-four-smt. Session medians were 3.281× and 2.949× in the winning direction, with 12/12 and 12/12 wins.

**Largest repeatable execution regression** was perturbed on wide-short. Session medians were 2.368× and 1.986× in the winning direction, with 12/12 and 12/12 wins.

| Case | Split | Mode | A execution | B execution | Execution direction | A first-use | B first-use | First-use direction |
| --- | --- | --- | ---: | ---: | --- | ---: | ---: | --- |
| chain-short | dev | unit | 0.911 | 0.970 | mixed | 0.696 | 0.742 | baseline |
| chain-short | dev | supplied | 0.949 | 0.980 | mixed | 0.763 | 0.783 | baseline |
| chain-short | dev | measured | 0.952 | 0.967 | mixed | 0.772 | 0.749 | baseline |
| chain-short | dev | perturbed | 0.955 | 0.971 | mixed | 0.767 | 0.779 | baseline |
| chain-short | dev | misleading | 0.958 | 0.978 | mixed | 0.771 | 0.779 | baseline |
| balanced-medium | dev | unit | 0.902 | 0.955 | mixed | 0.897 | 0.950 | mixed |
| balanced-medium | dev | supplied | 1.039 | 0.993 | mixed | 1.032 | 0.987 | mixed |
| balanced-medium | dev | measured | 1.047 | 0.888 | mixed | 1.040 | 0.882 | mixed |
| balanced-medium | dev | perturbed | 1.034 | 0.936 | mixed | 1.026 | 0.930 | mixed |
| balanced-medium | dev | misleading | 0.890 | 0.993 | mixed | 0.885 | 0.986 | mixed |
| wide-short | dev | unit | 0.453 | 0.667 | baseline | 0.440 | 0.589 | baseline |
| wide-short | dev | supplied | 0.523 | 0.623 | baseline | 0.502 | 0.544 | baseline |
| wide-short | dev | measured | 0.474 | 0.598 | baseline | 0.459 | 0.541 | baseline |
| wide-short | dev | perturbed | 0.422 | 0.506 | baseline | 0.411 | 0.459 | baseline |
| wide-short | dev | misleading | 0.428 | 0.619 | baseline | 0.413 | 0.559 | baseline |
| gating-four | dev | unit | 2.469 | 3.493 | candidate | 2.452 | 3.467 | candidate |
| gating-four | dev | supplied | 2.606 | 3.480 | candidate | 2.587 | 3.452 | candidate |
| gating-four | dev | measured | 2.512 | 3.198 | candidate | 2.495 | 3.163 | candidate |
| gating-four | dev | perturbed | 2.469 | 3.345 | candidate | 2.445 | 3.309 | candidate |
| gating-four | dev | misleading | 0.870 | 0.945 | baseline | 0.867 | 0.942 | baseline |
| adverse-original | dev | unit | 1.251 | 1.942 | candidate | 1.245 | 1.929 | candidate |
| adverse-original | dev | supplied | 1.229 | 2.128 | candidate | 1.224 | 2.100 | candidate |
| adverse-original | dev | measured | 1.283 | 1.571 | candidate | 1.276 | 1.563 | candidate |
| adverse-original | dev | perturbed | 1.359 | 1.879 | candidate | 1.352 | 1.869 | candidate |
| adverse-original | dev | misleading | 1.260 | 2.091 | candidate | 1.254 | 2.073 | candidate |
| gating-one | held-out | unit | 0.998 | 0.983 | mixed | 0.995 | 0.977 | mixed |
| gating-one | held-out | supplied | 0.998 | 0.980 | mixed | 0.994 | 0.975 | mixed |
| gating-one | held-out | measured | 1.016 | 0.981 | mixed | 1.012 | 0.976 | mixed |
| gating-one | held-out | perturbed | 0.996 | 0.988 | mixed | 0.992 | 0.982 | mixed |
| gating-one | held-out | misleading | 1.000 | 0.985 | mixed | 0.997 | 0.981 | mixed |
| gating-two | held-out | unit | 1.107 | 1.109 | candidate | 1.099 | 1.105 | candidate |
| gating-two | held-out | supplied | 1.100 | 1.100 | candidate | 1.095 | 1.096 | candidate |
| gating-two | held-out | measured | 1.113 | 1.092 | candidate | 1.109 | 1.087 | candidate |
| gating-two | held-out | perturbed | 1.104 | 1.097 | candidate | 1.099 | 1.092 | candidate |
| gating-two | held-out | misleading | 0.923 | 0.916 | baseline | 0.920 | 0.913 | baseline |
| gating-four-smt | held-out | unit | 3.055 | 2.931 | candidate | 3.022 | 2.910 | candidate |
| gating-four-smt | held-out | supplied | 3.281 | 2.949 | candidate | 3.228 | 2.928 | candidate |
| gating-four-smt | held-out | measured | 2.902 | 2.762 | candidate | 2.871 | 2.742 | candidate |
| gating-four-smt | held-out | perturbed | 3.173 | 2.878 | candidate | 3.126 | 2.858 | candidate |
| gating-four-smt | held-out | misleading | 1.008 | 0.882 | mixed | 1.004 | 0.880 | mixed |
| gating-eight-smt | held-out | unit | 1.876 | 1.896 | candidate | 1.858 | 1.887 | candidate |
| gating-eight-smt | held-out | supplied | 2.114 | 2.065 | candidate | 2.103 | 2.054 | candidate |
| gating-eight-smt | held-out | measured | 2.075 | 2.067 | candidate | 2.059 | 2.057 | candidate |
| gating-eight-smt | held-out | perturbed | 1.982 | 2.130 | candidate | 1.968 | 2.118 | candidate |
| gating-eight-smt | held-out | misleading | 0.834 | 0.816 | baseline | 0.831 | 0.814 | baseline |
| adverse-wide | held-out | unit | 1.308 | 1.226 | candidate | 1.299 | 1.220 | candidate |
| adverse-wide | held-out | supplied | 1.271 | 1.333 | candidate | 1.263 | 1.324 | candidate |
| adverse-wide | held-out | measured | 1.268 | 1.280 | candidate | 1.261 | 1.273 | candidate |
| adverse-wide | held-out | perturbed | 1.291 | 1.307 | candidate | 1.283 | 1.300 | candidate |
| adverse-wide | held-out | misleading | 1.235 | 1.299 | candidate | 1.227 | 1.292 | candidate |
| uneven-long | held-out | unit | 1.236 | 1.301 | candidate | 1.235 | 1.299 | candidate |
| uneven-long | held-out | supplied | 1.245 | 1.212 | candidate | 1.244 | 1.209 | candidate |
| uneven-long | held-out | measured | 1.164 | 1.319 | candidate | 1.161 | 1.317 | candidate |
| uneven-long | held-out | perturbed | 1.212 | 1.165 | candidate | 1.210 | 1.163 | candidate |
| uneven-long | held-out | misleading | 0.956 | 0.948 | mixed | 0.954 | 0.946 | mixed |
| image-fine | held-out | unit | 0.915 | 0.995 | mixed | 0.911 | 0.991 | mixed |
| image-fine | held-out | supplied | 0.941 | 1.049 | mixed | 0.937 | 1.044 | mixed |
| image-fine | held-out | measured | 0.963 | 1.058 | mixed | 0.959 | 1.053 | mixed |
| image-fine | held-out | perturbed | 0.948 | 1.015 | mixed | 0.944 | 1.011 | mixed |
| image-fine | held-out | misleading | 0.927 | 0.952 | mixed | 0.924 | 0.946 | mixed |
| irregular-42 | dev | unit | 0.521 | 0.525 | baseline | 0.513 | 0.518 | baseline |
| irregular-42 | dev | supplied | 0.594 | 0.592 | baseline | 0.590 | 0.589 | baseline |
| irregular-42 | dev | measured | 0.638 | 0.599 | baseline | 0.632 | 0.595 | baseline |
| irregular-42 | dev | perturbed | 0.666 | 0.661 | baseline | 0.659 | 0.654 | baseline |
| irregular-42 | dev | misleading | 0.582 | 0.602 | baseline | 0.578 | 0.598 | baseline |
| irregular-91 | held-out | unit | 0.625 | 0.552 | baseline | 0.618 | 0.546 | baseline |
| irregular-91 | held-out | supplied | 0.714 | 0.632 | baseline | 0.704 | 0.628 | baseline |
| irregular-91 | held-out | measured | 0.717 | 0.649 | baseline | 0.710 | 0.645 | baseline |
| irregular-91 | held-out | perturbed | 0.746 | 0.694 | baseline | 0.739 | 0.689 | baseline |
| irregular-91 | held-out | misleading | 0.679 | 0.576 | baseline | 0.668 | 0.570 | baseline |
| irregular-607 | held-out | unit | 0.733 | 0.720 | baseline | 0.724 | 0.713 | baseline |
| irregular-607 | held-out | supplied | 0.845 | 0.789 | baseline | 0.828 | 0.782 | baseline |
| irregular-607 | held-out | measured | 0.831 | 0.817 | baseline | 0.821 | 0.807 | baseline |
| irregular-607 | held-out | perturbed | 0.901 | 0.792 | baseline | 0.889 | 0.787 | baseline |
| irregular-607 | held-out | misleading | 0.787 | 0.753 | baseline | 0.781 | 0.742 | baseline |


[Experiment and methods](README.md)

Detailed benchmark evidence and historical validation records are preserved separately and are available on request.
