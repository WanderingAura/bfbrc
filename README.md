# Description
These are my attempts at the one billion row challenge using c++ (though you could say that I am mostly using C).

1. 01_1brc_main_simd.cpp: used a considerable amount of simd for line parsing, with branchy temperature parsing.
2. 02_1brc_no_chunks.cpp: used mostly standard library functions + clever branchless temperature parsing taken from the best java implementation of 1brc.
3. 03_1brc_chunked.cpp: instead of equally distributing the work to all threads, this program sets up a pool of 'tasks' that the threads pull from.

Surprisingly 1 is fastest on 16 threads and 3 is fastest on 8 threads on my AMD Ryzen 7700x.

# Build instructions

Set the CXX env var to clang++ for best results. Requires AVX512 support to build 
```
mkdir build
cd build && cmake ..
make
```

# to do
- 1brc_simd is suspiciously the fastest on 16 threads but 1brc_dyn is fastest on 8 threads: needs investigation
- multithread by default: see Ryan Fleury's article on multicore programming.
- my benchmarks tell me that the code in 02_1brc_no_chunks.cpp can run as fast as 25gb/s but it seems it can only do about 22gb/s when pulled out independently: investigate.
- use more avx512 instructions for 2 and 3.