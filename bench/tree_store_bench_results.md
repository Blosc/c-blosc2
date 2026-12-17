# Results

Keys: 1000 (10 groups x 10 subgroups x 10 leaves), bytes/value: 65536
Ordered insertion; fixed-seed shuffled reads; disk embedding disabled.
Open/close averages: 5 sequential runs; filesystem cache is not cleared.
[Memory set (s/key)]: 0.000000401 s
[Memory close (s/store)]: 0.000000261 s
[Memory get/read/free (s/key)]: 0.000002735 s
[Memory close after get (s/store)]: 0.000000149 s
[B2D set (s/key)]: 0.001563728 s
[B2D close after set (s/store)]: 0.001574277 s
[B2Z set (s/key)]: 0.001563543 s
[B2Z close after set (s/store)]: 0.023481228 s
[B2D get/read/free RDONLY (s/key)]: 0.000014829 s
[B2D close after get RDONLY (s/store)]: 0.000000297 s
[B2D get/read/free RDWR (s/key)]: 0.000013408 s
[B2D close after get RDWR (s/store)]: 0.002251319 s
[B2Z get/read/free RDONLY (s/key)]: 0.000013441 s
[B2Z close after get RDONLY (s/store)]: 0.000000336 s
[B2Z get/read/free RDWR (s/key)]: 0.000014012 s
[B2Z close after get RDWR (s/store)]: 0.021480718 s
[B2D open RDONLY (s/store)]: 0.001560257 s
[B2D close RDONLY (s/store)]: 0.000000093 s
[B2Z open RDONLY (s/store)]: 0.002717376 s
[B2Z close RDONLY (s/store)]: 0.000000137 s
[B2D open RDWR (s/store)]: 0.001606782 s
[B2D close RDWR (s/store)]: 0.001579673 s
[B2Z open RDWR (s/store)]: 0.021465041 s
[B2Z close RDWR (s/store)]: 0.021883191 s

## CPU Parameters

The specifications for the CPU were obtained by running `lscpu`.

11th Gen Intel(R) Core(TM) i5-1155G7 2.50GHz.

Number of cores: 8.

Cache parameters:
- L1d: 192 KiB (4 instances)
- L1i: 128 KiB (4 instances)
- L2:  5 MiB (4 instances)
- L3:  8 MiB (1 instance)

# RAM Parameters
16 GB DDR4
