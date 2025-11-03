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

# main ideas
- fixed point parsing of xy.z fp numbers into xyz integers
- have several independent streams of execution within one thread (i.e. breaking dependencies so that the main parsing loop can be unrolled into multiple streams of execution to be better for modern superscalar architecture CPUs)
- threading: this is the main performance win. From 1 to 16 threads usually >10x the speed.
- struct field order and alignment matters: the first field should be the first accessed and should be cache line aligned
- memory mapping the file. note that this only works well on linux when THP is enabled. otherwise there will be a huge number of os page faults, slowing everything down.
- using simd to read up to 64 bytes at a time.
- simd with a register (SWAR). this idea was taken from the best java implementation.
- stringzilla hash function: this is the fastest hash function i've found for short strings

# to do
- 1brc_simd is suspiciously the fastest on 16 threads but 1brc_dyn is fastest on 8 threads: needs investigation
- multithread by default: see Ryan Fleury's article on multicore programming.
- my benchmarks tell me that the code in 02_1brc_no_chunks.cpp can run as fast as 25gb/s but it seems it can only do about 22gb/s when pulled out independently: investigate.
- use more avx512 instructions for 2 and 3.
- further investigation is required to see whether memory mapping is really the best way to go... it's possible that chunking async io into a fixed size buffer would be faster?
- load file onto a ramdisk to check if there are differences. (i need more ram)
- memory bandwidth is about 50gb/s for my cpu and ram, but i'm getting symptoms of being memory bottlenecked at 23gb/s (very little performance improvement upon adding more threads). why? need investigate.
- handroll a simple xor hash?