# Three MergeReg search profiles on SPEC CPU 2026

This comparison covers 17 distinct programs. The 51 MergeReg builds, 17 stock controls, and 17 HyFM+HyBF controls passed the SPEC test workload. Builds used LLVM 23.1.6 AArch64 Linux Full LTO with a common `--lto-O2` link setting. C and C++ use `-Os`. The Fortran-only programs use Flang's `-O2` and an unlimited stack for workload validation across all five configurations. HyFM+HyBF results combine validated archived runs and new runs.

| MergeReg profile | Whole-function phase | Dedicated branch phase | General-region phase |
| --- | --- | --- | --- |
| Reference | HyFM queue | HyBF candidate enumeration | |
| Reference + general | HyFM queue | HyBF candidate enumeration | MergeReg general-region search |
| HyFM + general | HyFM queue | | MergeReg general-region search |

One plugin supplied all three MergeReg profiles. They use the same lowering, native size gate, and per-candidate limit where the MergeReg batch scheduler applies. Whole-function trials use the reference queue's singleton checks. The dedicated branch phase and general-region phase use batches of up to 256. The general-region enumerator includes branch regions alongside other regions.

FlightDM and NEST passed the stock and HyBF-only workloads. For both programs, HyFM+HyBF and HyFM alone terminated with SIGSEGV. Each program enters the plot after all five plotted configurations pass its test workload.

FlightDM's three MergeReg configurations passed. Reference and Reference + general each saved 4,272 linked `.text` bytes against stock. HyFM search + general saved 4,160 bytes.

## Linked text saved against stock

Cells show bytes saved and their percentage of linked stock `.text`. Negative savings indicate growth. The total uses pooled bytes.

| Benchmark | Stock text bytes | HyFM+HyBF | Reference | Reference + general | HyFM search + general |
| --- | ---: | ---: | ---: | ---: | ---: |
| ASTC | 174,492 | 484 (0.28%) | 428 (0.25%) | 1,392 (0.80%) | 1,192 (0.68%) |
| Zstandard | 201,932 | 3,828 (1.90%) | 3,156 (1.56%) | 4,632 (2.29%) | 4,516 (2.24%) |
| FLAC | 177,664 | 1,788 (1.01%) | 2,020 (1.14%) | 3,276 (1.84%) | 3,292 (1.85%) |
| LBM | 6,668 | 8 (0.12%) | 0 (0.00%) | 16 (0.24%) | 16 (0.24%) |
| XZ | 78,412 | -348 (-0.44%) | 496 (0.63%) | 1,048 (1.34%) | 1,036 (1.32%) |
| NAB | 56,648 | 828 (1.46%) | 80 (0.14%) | 324 (0.57%) | 268 (0.47%) |
| NTest | 73,512 | 60 (0.08%) | 124 (0.17%) | 124 (0.17%) | 124 (0.17%) |
| SealCrypto | 158,424 | -1,956 (-1.23%) | 48 (0.03%) | 148 (0.09%) | 96 (0.06%) |
| Graph500 | 12,672 | 0 (0.00%) | 0 (0.00%) | 52 (0.41%) | 52 (0.41%) |
| Stockfish | 153,868 | 1,124 (0.73%) | 16 (0.01%) | 40 (0.03%) | 28 (0.02%) |
| SPH-EXA | 24,120 | 8 (0.03%) | 0 (0.00%) | 0 (0.00%) | 0 (0.00%) |
| NAMD | 82,200 | 11,540 (14.04%) | 208 (0.25%) | 968 (1.18%) | 1,380 (1.68%) |
| Neutron | 17,876 | 740 (4.14%) | 212 (1.19%) | 332 (1.86%) | 332 (1.86%) |
| TeaLeaf | 18,516 | 0 (0.00%) | 8 (0.04%) | 16 (0.09%) | 16 (0.09%) |
| POT3D | 1,066,056 | 1,836 (0.17%) | 1,628 (0.15%) | 8,656 (0.81%) | 8,680 (0.81%) |
| CloverLeaf | 1,044,760 | 500 (0.05%) | 312 (0.03%) | 4,576 (0.44%) | 4,268 (0.41%) |
| SQLite | 519,932 | -480 (-0.09%) | 200 (0.04%) | 4,964 (0.95%) | 4,984 (0.96%) |
| **Total (17)** | 3,867,752 | 19,960 (0.52%) | 8,936 (0.23%) | 30,564 (0.79%) | 30,280 (0.78%) |

## Accepted merges and build time

| Benchmark | Profile | Linked text bytes | Whole | Dedicated branch | General | Build seconds |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| ASTC | Reference | 174,064 | 2 | 3 | — | 39.4 |
| ASTC | Reference + general | 173,100 | 2 | 3 | 26 | 155.1 |
| ASTC | HyFM search + general | 173,300 | 2 | — | 27 | 148.4 |
| Zstandard | Reference | 198,776 | 17 | 19 | — | 74.8 |
| Zstandard | Reference + general | 197,300 | 17 | 19 | 57 | 572.0 |
| Zstandard | HyFM search + general | 197,416 | 17 | — | 70 | 547.8 |
| FLAC | Reference | 175,644 | 12 | 8 | — | 48.8 |
| FLAC | Reference + general | 174,388 | 12 | 8 | 55 | 181.5 |
| FLAC | HyFM search + general | 174,372 | 12 | — | 66 | 177.2 |
| LBM | Reference | 6,668 | 0 | 0 | — | 4.0 |
| LBM | Reference + general | 6,652 | 0 | 0 | 1 | 6.1 |
| LBM | HyFM search + general | 6,652 | 0 | — | 1 | 5.7 |
| XZ | Reference | 77,916 | 7 | 1 | — | 39.5 |
| XZ | Reference + general | 77,364 | 7 | 1 | 14 | 281.7 |
| XZ | HyFM search + general | 77,376 | 7 | — | 15 | 194.4 |
| NAB | Reference | 56,568 | 2 | 3 | — | 13.9 |
| NAB | Reference + general | 56,324 | 2 | 3 | 18 | 194.3 |
| NAB | HyFM search + general | 56,380 | 2 | — | 17 | 184.5 |
| NTest | Reference | 73,388 | 4 | 0 | — | 21.9 |
| NTest | Reference + general | 73,388 | 4 | 0 | 0 | 45.4 |
| NTest | HyFM search + general | 73,388 | 4 | — | 0 | 44.6 |
| SealCrypto | Reference | 158,376 | 2 | 0 | — | 46.0 |
| SealCrypto | Reference + general | 158,276 | 2 | 0 | 7 | 124.6 |
| SealCrypto | HyFM search + general | 158,328 | 2 | — | 7 | 111.9 |
| Graph500 | Reference | 12,672 | 0 | 0 | — | 4.4 |
| Graph500 | Reference + general | 12,620 | 0 | 0 | 1 | 32.2 |
| Graph500 | HyFM search + general | 12,620 | 0 | — | 1 | 31.8 |
| Stockfish | Reference | 153,852 | 1 | 0 | — | 45.6 |
| Stockfish | Reference + general | 153,828 | 1 | 0 | 4 | 176.9 |
| Stockfish | HyFM search + general | 153,840 | 1 | — | 2 | 163.9 |
| SPH-EXA | Reference | 24,120 | 0 | 0 | — | 5.1 |
| SPH-EXA | Reference + general | 24,120 | 0 | 0 | 0 | 8.2 |
| SPH-EXA | HyFM search + general | 24,120 | 0 | — | 0 | 7.6 |
| NAMD | Reference | 81,992 | 2 | 3 | — | 14.9 |
| NAMD | Reference + general | 81,232 | 2 | 3 | 40 | 253.6 |
| NAMD | HyFM search + general | 80,820 | 2 | — | 40 | 218.3 |
| Neutron | Reference | 17,664 | 4 | 1 | — | 7.5 |
| Neutron | Reference + general | 17,544 | 4 | 1 | 3 | 54.3 |
| Neutron | HyFM search + general | 17,544 | 4 | — | 4 | 54.1 |
| TeaLeaf | Reference | 18,508 | 1 | 0 | — | 5.9 |
| TeaLeaf | Reference + general | 18,500 | 1 | 0 | 2 | 48.0 |
| TeaLeaf | HyFM search + general | 18,500 | 1 | — | 2 | 45.0 |
| POT3D | Reference | 1,064,428 | 3 | 4 | — | 40.7 |
| POT3D | Reference + general | 1,057,400 | 3 | 4 | 73 | 315.3 |
| POT3D | HyFM search + general | 1,057,376 | 3 | — | 69 | 285.2 |
| CloverLeaf | Reference | 1,044,448 | 0 | 2 | — | 21.0 |
| CloverLeaf | Reference + general | 1,040,184 | 0 | 2 | 63 | 714.0 |
| CloverLeaf | HyFM search + general | 1,040,492 | 0 | — | 67 | 716.4 |
| SQLite | Reference | 519,732 | 39 | 16 | — | 531.6 |
| SQLite | Reference + general | 514,968 | 39 | 16 | 157 | 3489.2 |
| SQLite | HyFM search + general | 514,948 | 39 | — | 174 | 3336.2 |

## Remaining-program run order

The queue is ordered by estimated build cost, using source size and the known cost of the larger Full LTO builds. Each program uses one SPEC entry and five build configurations. The plot includes programs after all five results are validated.

The queue has 63 recorded results out of 130 configurations. Of those, 51 passed validation.

Stock checks for later programs run when the VM has capacity. After the current jobs finish, the queue checks for missing attempts and retries linkers that were killed, one profile at a time.

| Position | SPEC entry | Status |
| ---: | --- | --- |
| 1 | 881.neutron_s | Complete |
| 2 | 811.tealeaf_s | Complete |
| 3 | 800.pot3d_s | Complete |
| 4 | 820.cloverleaf_s | Complete |
| 5 | 749.fotonik3d_r | 4/5 validated, build failed |
| 6 | 748.flightdm_r | 4/5 validated, workload failed |
| 7 | 767.nest_r | 1/5 validated, build failed, workload failed |
| 8 | 736.ocio_r | 3/5 validated, build failed |
| 9 | 708.sqlite_r | Complete |
| 10 | 710.omnetpp_r | 1/5 validated |
| 11 | 709.cactus_r | 1/5 validated |
| 12 | 734.vpr_r | 1/5 validated |
| 13 | 838.diamond_s | 1/5 validated |
| 14 | 727.cppcheck_r | 1/5 validated |
| 15 | 772.marian_r | 1/5 validated |
| 16 | 722.palm_r | 1/5 validated |
| 17 | 846.minizinc_s | 0/5 validated, build failed |
| 18 | 765.roms_r | 1/5 validated |
| 19 | 714.cpython_r | 1/5 validated |
| 20 | 737.gmsh_r | 1/5 validated |
| 21 | 753.ns3_r | 0/5 validated, build failed |
| 22 | 735.gem5_r | 0/5 validated, build failed |
| 23 | 729.abc_r | 3/5 validated |
| 24 | 766.femflow_r | 1/5 validated |
| 25 | 721.gcc_r | 0/5 validated, build failed |
| 26 | 723.llvm_r | 0/5 validated, build failed |

[Plot](spec2026-search-variants.png) · [Raw SPEC records](spec2026-search-variants-results.jsonl) · [Archived comparison](spec2026-hybrid-results.jsonl)
