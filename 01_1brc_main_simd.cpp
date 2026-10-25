#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <immintrin.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>
#include <pthread.h>

#include "1brc_utils.hpp"
#include "stringzilla/hash.h"
const constexpr u32 MAX_WEATHER_STATION_NUM = 500;
const constexpr u32 MAX_STATION_NAME_LEN = 32;
const constexpr u32 HASH_TABLE_LEN = 64 * 1024;
static_assert(HASH_TABLE_LEN == 0x10000, "we currently use uint16 overflow to calc the hash, so length must be this");

typedef struct StationDataTag_
{
    // TODO: could try changing these to u32s
    u32 occurrences;
    s32 total;
    s16 max = -1000;
    s16 min = 1000;
} StationData;

// typedef struct
// {
//     char name[MAX_STATION_NAME_LEN];
// } StationName;

typedef struct
{
    alignas(32) char names[HASH_TABLE_LEN][MAX_STATION_NAME_LEN];
    alignas(16) StationData data[HASH_TABLE_LEN];
    u32 stationCount;
} Stations;

Stations* stations;
void MergeStations(Stations* merged, u32 numThreads)
{
    for (u32 i = 0; i < HASH_TABLE_LEN; i++)
    {
        // this is completely fucked
        // the hash tables are not the same...
        if (stations[0].data[i].occurrences == 0)
        {
            continue;
        }
        
        s32 max = stations[0].data[i].max;
        s32 min = stations[0].data[i].min;
        s32 total = stations[0].data[i].total;
        u32 occurrences = stations[0].data[i].occurrences;
        for (u32 threadIdx = 1; threadIdx < numThreads; threadIdx++)
        {
            max = max < stations[threadIdx].data[i].max ? stations[threadIdx].data[i].max : max;
            min = stations[threadIdx].data[i].min < min ? stations[threadIdx].data[i].min : min;
            total += stations[threadIdx].data[i].total;
            occurrences += stations[threadIdx].data[i].occurrences;
        }

        merged->data[i].max = max;
        merged->data[i].min = min;
        merged->data[i].total = total;
        merged->data[i].occurrences = occurrences;
        strncpy(merged->names[i], stations[0].names[i], MAX_STATION_NAME_LEN);
    }
}

struct ThreadParams1BRC
{
    u8* buf;
    u64 count;
    u32 threadIdx;
};

typedef struct
{
    s32 semicolon;
    s32 newline;
} SplitPoints;
SplitPoints SplitLineSIMD(const char* line)
{
    __m256i data = _mm256_loadu_si256((const __m256i*)line);

    __m256i sc = _mm256_set1_epi8(';');
    __m256i nl = _mm256_set1_epi8('\n');

    __m256i semicolon_cmp = _mm256_cmpeq_epi8(data, sc);
    __m256i newline_cmp = _mm256_cmpeq_epi8(data, nl);

    u32 semicolon_mask = _mm256_movemask_epi8(semicolon_cmp);
    u32 newline_mask = _mm256_movemask_epi8(newline_cmp);

    return {__builtin_ctz(semicolon_mask), __builtin_ctz(newline_mask)};
}

u32 HashStringSIMD(const char* data, u32 len)
{
    __mmask32 mask = _cvtu32_mask32((1u << len) - 1);
    __m256i x = _mm256_maskz_loadu_epi8(mask, data);

    __m256i rot = _mm256_or_si256(_mm256_slli_si256(x, 3),
                                  _mm256_srli_si256(x, 13));
    x = _mm256_xor_si256(x, rot);

    __m128i hi = _mm256_extracti128_si256(x, 1);
    __m128i lo = _mm256_castsi256_si128(x);
    __m128i mix128 = _mm_xor_si128(hi, lo);
    u64 tmp[2];
    _mm_storeu_si128((__m128i*)tmp, mix128);
    u64 h = tmp[0] ^ tmp[1];
    u32 v = (u32)(h ^ (h >> 32));
    v ^= v >> 16;
    v *= 0x7feb352dU;
    v ^= v >> 15;
    v *= 0x846ca68bU;
    return v % HASH_TABLE_LEN;
}

static void UpdateDataThread(s64 temp, char* nameStart, u32 nameLen, u32 threadIdx)
{
    bool found = false;
    // add to array if not exists
    u16 hash = sz_hash(nameStart, nameLen, 0);
    u16 i = 1;
    
#if 0 // if we assume no hash collisions we can get rid of this
    while (stations[threadIdx].data[hash].occurrences != 0 && CompareStrings(nameStart, stations[threadIdx].names[hash], nameLen) == 0)
    {
        hash = hash + i;
        i++;
    }
#endif

#if 0 // for some reason this is slower than the branch?
    __mmask32 mask = _cvtu32_mask32((1u << nameLen) - 1);
    __m256i input = _mm256_maskz_loadu_epi8(mask, nameStart);
    _mm256_storeu_si256((__m256i*)stations[threadIdx].names[hash], input);
#else
    if (__builtin_expect(stations[threadIdx].data[hash].occurrences == 0, 0))
    {
        strncpy(stations[threadIdx].names[hash], nameStart, nameLen);
        stations[threadIdx].stationCount++;
    }
#endif
    // matched hash, will increment this field
    if (stations[threadIdx].data[hash].max < temp)
    {
        stations[threadIdx].data[hash].max = temp;
    }
    if (stations[threadIdx].data[hash].min > temp)
    {
        stations[threadIdx].data[hash].min = temp;
    }

    stations[threadIdx].data[hash].total += temp;
    stations[threadIdx].data[hash].occurrences += 1;
}

static inline s32 CharToDigit(u8 c)
{
    return c - '0';
}
[[maybe_unused]] static s64 ParseTemperature(u8* buf, u64 startIndex, u64 newLineIndex)
{

    static s64 POWERS_OF_10[3] = {10, 100, 1000};
    s64 temperature = CharToDigit(buf[newLineIndex-1]);
    
    u64 currentPowerIndex = 0;
    for (u64 i = newLineIndex - 3; i > startIndex; i--)
    {
        temperature += CharToDigit(buf[i]) * POWERS_OF_10[currentPowerIndex];
        currentPowerIndex++;
    }

    if (buf[startIndex] == '-')
    {
        temperature = -temperature;
    }
    else
    {
        temperature += CharToDigit(buf[startIndex]) * POWERS_OF_10[currentPowerIndex];
    }
    return temperature;
}

// stolen from 1brc's best java implementation (same as 02_1brc_no_chunks.cpp)
// branchless: the branchy version above mispredicts on the sign and digit count ~0.3 times per row
static inline s32 ParseTemperatureBranchless(const u8* start)
{
    s64 packedNum = *(const s64*)start;
    s32 decimalPointPos = __builtin_ctzl(~packedNum & 0x10101000UL);
    int shift = 28 - decimalPointPos;
    // neg is -1 if negative, 0 otherwise
    long neg = (~packedNum << 59) >> 63;
    long designMask = ~(neg & 0xFF);
    // Align the number to a specific position and transform the ascii to digit value
    long digits = ((packedNum & designMask) << shift) & 0x0F000F0F00L;
    long absValue = ((digits * 0x640a0001) >> 32) & 0x3FF;
    return (absValue ^ neg) - neg;
}

void Calculate1BRCThread(u8* buf, u64 count, u32 threadIdx)
{
    u64 index = 0;
    while (index < count)
    {
        // get length of line starting at index
        SplitPoints sp = SplitLineSIMD((char*)buf + index);
        u64 semicolonIndex = index + sp.semicolon;
        u64 newlineIndex = index + sp.newline;

#if 1
        s32 temp = ParseTemperatureBranchless(buf + semicolonIndex + 1);
#else
        s32 temp = ParseTemperature(buf, semicolonIndex+1, newlineIndex);
#endif
        UpdateDataThread(temp, (char*)buf+index, semicolonIndex-index, threadIdx);
        index = newlineIndex+1;
    }
}
void* ThreadEntry1BRC(void* arg)
{
    ThreadParams1BRC* params = (ThreadParams1BRC*)arg;

    // thread priority and affinity don't seem to make much difference.
    // and when used together it just fucks up the responsiveness of the computer
#if 0
    pthread_t thisThread = pthread_self();

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);        // clear cpuset
    CPU_SET(params->threadIdx, &cpuset);

    int s = pthread_setaffinity_np(thisThread, sizeof(cpu_set_t), &cpuset);
    if (s != 0) {
        perror("pthread_setaffinity_np");
        return nullptr;
    }

    struct sched_param param;
    int policy = SCHED_FIFO;          // real-time, first-in-first-out
    param.sched_priority = 10;

    int ret = pthread_setschedparam(thisThread, policy, &param);
    if (ret != 0)
    {
        perror("pthread_setschedparam");
        return nullptr;
    }
#endif

    Calculate1BRCThread(params->buf, params->count, params->threadIdx);
    return nullptr;
}

void NWaySplitNumber(u64 count, u64* splitIndices, u32 n)
{
    u64 blockLength = count/n;

    for (u32 i = 0; i < n; i++)
    {
        splitIndices[i] = blockLength * i;
    }

    splitIndices[n] = count;
}

u32 GetNewLineIdxSIMD(u8* start)
{
    __m256i data = _mm256_loadu_si256((const __m256i*)start);

    __m256i nl = _mm256_set1_epi8('\n');

    __m256i newline_cmp = _mm256_cmpeq_epi8(data, nl);

    u32 newline_mask = _mm256_movemask_epi8(newline_cmp);

    return __builtin_ctz(newline_mask);

}

void MoveSplitsToNewlines(u8* buf, u64* splitIndices, u32 numBlocks)
{
    // loop from 1 to n-1 because splitIndices suck.
    for (u32 i = 1; i < numBlocks; i++)
    {
        u64 splitIdx = splitIndices[i];
        u64 newSplitIdx = splitIdx + GetNewLineIdxSIMD(buf + splitIdx);
        splitIndices[i] = newSplitIdx + 1;
    }
}

void WriteStationData(const Stations& stations)
{
    
    FILE* file = fopen("station_data.txt", "a");
    if (!file)
    {
        fprintf(stderr, "failed to open station data file for writing\n");
    }
    for (u32 stationIndex = 0; stationIndex < HASH_TABLE_LEN; stationIndex++)
    {
        if (stations.data[stationIndex].occurrences == 0)
        {
            continue;
        }

        float min = (float)stations.data[stationIndex].min / 10.0f;
        float max = (float)stations.data[stationIndex].max / 10.0f;

        float avg = (float)stations.data[stationIndex].total / ((float)stations.data[stationIndex].occurrences * 10.0f);

        char line[64];
        s32 n = sprintf(line, "%s;min:%.1f,max:%.1f,avg:%.1f\n",
            stations.names[stationIndex], min, max, avg);
        if (n <= 0)
        {
            fprintf(stderr, "sprintf failed\n");
        }
        fwrite(line, 1, n, file);
    }
    fwrite("\n\n", 1, 2, file);
    fclose(file);
}
void Run1BRC(const char* name, u64 count, u32 numThreads)
{
    static const u32 PADDING = 512;
    Stations totalStations;

    stations = new Stations[numThreads]();
    int fd = open(name, O_RDONLY);
    if (fd < 0)
    {
        fprintf(stderr, "open file failed\n");
    }
    // posix_fadvise(fd, 0, count, POSIX_FADV_WILLNEED);
    u8* buf = (u8*)mmap(NULL, count, PROT_READ, MAP_PRIVATE, fd, 0);
    if (!buf)
    {
        fprintf(stderr, "memory map failed\n");
    }
    // madvise(buf, count, MADV_WILLNEED);
    u64 splitIndices[MAX_THREADS+1];
    NWaySplitNumber(count, splitIndices, numThreads);
    MoveSplitsToNewlines(buf, splitIndices, numThreads);
    
    pthread_t threads[MAX_THREADS];
    ThreadParams1BRC params[MAX_THREADS];
    for (u32 i = 0; i < numThreads; i++)
    {
        u64 blockSize = splitIndices[i+1] - splitIndices[i];

        params[i].threadIdx = i;
        params[i].buf = buf + splitIndices[i];
        params[i].count = blockSize;
        posix_fadvise(fd, splitIndices[i], blockSize, POSIX_FADV_WILLNEED);
        pthread_create(&threads[i], nullptr, ThreadEntry1BRC, &params[i]);
    }

    for (u32 i = 0; i < numThreads; i++)
    {
        pthread_join(threads[i], nullptr);
    }

    totalStations = {};
    MergeStations(&totalStations, numThreads);
    delete[] stations;

    munmap(buf, count);
    close(fd);
#if 0
        tester->state = TestState_Completed;
#endif
    WriteStationData(totalStations);
}

int main(int argc, char** argv)
{
    struct stat fileStat;
    if (argc != 2 && argc != 3)
    {
        fprintf(stderr, "Usage: %s filename [num_threads]\n", argv[0]);
        return 1;
    }
    u32 numThreads = ParseNumThreads(argc, argv);
    if (numThreads == 0)
    {
        return 1;
    }

    int ret = stat(argv[1], &fileStat);
    if (ret < 0)
    {
        fprintf(stderr, "stat failed\n");
    }

    u64 fileSize = fileStat.st_size;

    Run1BRC(argv[1], fileSize, numThreads);
}