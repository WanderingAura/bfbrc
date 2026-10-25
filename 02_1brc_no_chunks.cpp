
#include <stdio.h>
#include <sys/mman.h>
#include <string.h>
#include <memory.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <x86intrin.h>

#include "1brc_utils.hpp"
#include "stringzilla/hash.h"

const constexpr u32 MAX_STATION_NAME_LEN = 32;
const constexpr u32 MAX_LINE_LEN = 32;
const constexpr u32 MAX_STATION_NUM = 10000;
const constexpr u32 HASH_TABLE_LEN = 64 * 1024;
static_assert(HASH_TABLE_LEN == 0x10000, "we currently use uint16 overflow to calc the hash, so length must be this");

struct HashesArray
{
    u32 curIdx = 0;
    u16 data[MAX_STATION_NUM];
};

struct StationData
{
    // TODO: could try changing these to u32s
    u32 occurrences;
    s32 total;
    s16 max = -1000;
    s16 min = 1000;
};

struct Stations
{
    alignas(32) char names[HASH_TABLE_LEN][MAX_STATION_NAME_LEN];
    alignas(16) StationData data[HASH_TABLE_LEN];
    u32 stationCount;
};

struct ThreadParams1BRC
{
    u8* buf;
    u64 count;
    u32 threadIdx;
};


void NWaySplitNumber(u64 count, u64* splitIndices, u32 n)
{
    u64 blockLength = count/n;

    for (u32 i = 0; i < n; i++)
    {
        splitIndices[i] = blockLength * i;
    }

    splitIndices[n] = count;
}

template <u32 NUM_STREAMS>
struct StdLibParser
{
    alignas(64) u8* curPos[NUM_STREAMS];
    u64 nameLen[NUM_STREAMS];
    u8* nameStart[NUM_STREAMS];
    u8* endPos[NUM_STREAMS];
    alignas(64) s16 temps[NUM_STREAMS];
    u16 hashes[NUM_STREAMS];

    void inline Initialise(u8* buf, u64 size)
    {
        u64 blockSize = size / NUM_STREAMS;

        curPos[0] = buf;
        for (u32 i = 1; i < NUM_STREAMS; i++)
        {
            u8* target = buf + blockSize * i;
            curPos[i] = (u8*)memchr(target, '\n', MAX_LINE_LEN) + 1;
            endPos[i-1] = curPos[i];
        }

        endPos[NUM_STREAMS - 1] = buf + size;
    }

    bool inline ContinueStreaming()
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            if (curPos[i] >= endPos[i])
            {
                return false;
            }
        }
        return true;
    }

    void GetNextLine()
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            // get the semicolon pos
            u8* scPos = (u8*)memchr(curPos[i], ';', 32);
            nameLen[i] = scPos - curPos[i];
            hashes[i] = sz_hash((char*)curPos[i], nameLen[i], 0);
            nameStart[i] = curPos[i];
            curPos[i] = scPos + 1;
        }
    }

    // stolen from 1brc's best java implementation
    // Special method to convert a number in the ascii number into an int without branches created by Quan Anh Mai.
    s32 ParseNumber(s32 decimalPointPos, s64 packedNum)
    {
        int shift = 28 - decimalPointPos;
        // neg is -1 if negative, 0 otherwise
        long neg = (~packedNum << 59) >> 63;
        long designMask = ~(neg & 0xFF);
        // Align the number to a specific position and transform the ascii to digit value
        long digits = ((packedNum & designMask) << shift) & 0x0F000F0F00L;
        // Now digits is in the form 0xUU00TTHH00 (UU: units digit, TT: tens digit, HH: hundreds digit)
        // 0xUU00TTHH00 * (100 * 0x1000000 + 10 * 0x10000 + 1) =
        // 0x000000UU00TTHH00 + 0x00UU00TTHH000000 * 10 + 0xUU00TTHH00000000 * 100
        long absValue = ((digits * 0x640a0001) >> 32) & 0x3FF;
        return (absValue ^ neg) - neg;
    }

    void inline ParseTemp()
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            s64 packedNum = *(s64*)curPos[i];
            // also stolen from 1brc's best java implementation
            // TODO: try understand why this works
            s32 decimalPointPos = __builtin_ctzl(~packedNum & 0x10101000UL);
            temps[i] = ParseNumber(decimalPointPos, packedNum);
            curPos[i] += (decimalPointPos >> 3) + 3;
        }
    }

    void inline UpdateData(Stations* stations)
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            StationData* data = &stations->data[hashes[i]];
            if (data->occurrences == 0)
            {
                strncpy(stations->names[hashes[i]], (char*)nameStart[i], nameLen[i]);
            }
            if (data->max < temps[i])
            {
                data->max = temps[i];
            }
            if (data->min > temps[i])
            {
                data->min = temps[i];
            }

            data->total += temps[i];
            data->occurrences += 1;
        }
    }

    void inline UpdateDataAndRecordHash(Stations* stations, HashesArray* recordedHashes)
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            StationData& data = stations->data[hashes[i]];

#if 0
            int offset = 1;
            while (data.occurrences != 0 && strncmp((char*)nameStart[i], stations->names[hashes[i]], nameLen[i]) != 0)
            {
                data = stations->data[hashes[i]+offset];
                offset++;
            }
#endif
            if (data.occurrences == 0)
            {
                strncpy(stations->names[hashes[i]], (char*)nameStart[i], nameLen[i]);
                recordedHashes->data[recordedHashes->curIdx++] = hashes[i];
            }
            if (data.max < temps[i])
            {
                data.max = temps[i];
            }
            if (data.min > temps[i])
            {
                data.min = temps[i];
            }

            data.total += temps[i];
            data.occurrences += 1;
        }
    }

    void GetNextLine(u32 i)
    {
        u8* scPos = (u8*)memchr(curPos[i], ';', 32);
        nameLen[i] = scPos - curPos[i];
        hashes[i] = sz_hash((char*)curPos[i], nameLen[i], 0);
        nameStart[i] = curPos[i];
        curPos[i] = scPos + 1;
    }
    void ParseTemp(u32 i)
    {
        s64 packedNum = *(s64*)curPos[i];
        // also stolen from 1brc's best java implementation
        // TODO: try understand why this works
        s32 decimalPointPos = __builtin_ctzl(~packedNum & 0x10101000UL);
        temps[i] = ParseNumber(decimalPointPos, packedNum);
        curPos[i] += (decimalPointPos >> 3) + 3;
    }

    void UpdateData(Stations* stations, u32 i)
    {
        StationData& data = stations->data[hashes[i]];
        if (data.occurrences == 0)
        {
            strncpy(stations->names[hashes[i]], (char*)nameStart[i], nameLen[i]);
        }
        if (data.max < temps[i])
        {
            data.max = temps[i];
        }
        if (data.min > temps[i])
        {
            data.min = temps[i];
        }

        data.total += temps[i];
        data.occurrences += 1;
    }

    void ProcessLeftOvers(Stations* stations)
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            while (curPos[i] < endPos[i])
            {
                GetNextLine(i);
                ParseTemp(i);
                UpdateData(stations, i);
            }
        }
    }
};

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

HashesArray stdLibHashes = {};
Stations* ParseStdLibStations;

void ParseTempStdLibThreaded(u8* buf, u64 size, u32 threadIdx)
{
    const int NUM_STREAMS = 2;
    StdLibParser<NUM_STREAMS> parseState;
    parseState.Initialise(buf, size);
    while (parseState.ContinueStreaming())
    {
        parseState.GetNextLine();
        parseState.ParseTemp();
        if (threadIdx == 0)
        {
            parseState.UpdateDataAndRecordHash(&ParseStdLibStations[threadIdx], &stdLibHashes);
        }
        else
        {
            parseState.UpdateData(&ParseStdLibStations[threadIdx]);
        }
    }
    parseState.ProcessLeftOvers(&ParseStdLibStations[threadIdx]);
}

void* ThreadEntry1BRCStdLibOptimized(void* arg)
{
    ThreadParams1BRC* params = (ThreadParams1BRC*)arg;

    ParseTempStdLibThreaded(params->buf, params->count, params->threadIdx);
    return nullptr;
}

void PrintStationData(const Stations& stations, HashesArray hashes)
{
    FILE* file = fopen("station_data.txt", "w");
    if (!file)
    {
        fprintf(stderr, "failed to open station data file for writing\n");
    }
    fprintf(stdout, "{");
    for (u32 i = 0; i < hashes.curIdx; i++)
    {
        u16 hash = hashes.data[i];
        if (stations.data[hash].occurrences == 0)
        {
            fprintf(stderr, "station with no occurrences in hashes array\n");
            continue;
        }

        float min = (float)stations.data[hash].min / 10.0f;
        float max = (float)stations.data[hash].max / 10.0f;

        float avg = (float)stations.data[hash].total / ((float)stations.data[hash].occurrences * 10.0f);

        if (i < hashes.curIdx - 1)
        {
            fprintf(stdout, "%s=%.1f/%.1f/%.1f, ", stations.names[hash], min, avg, max);
        }
        else
        {
            fprintf(stdout, "%s=%.1f/%.1f/%.1f", stations.names[hash], min, avg, max);
        }
    }
    fprintf(stdout, "}\n");
    fclose(file);
}

int CompareStationNames(const void* h1, const void* h2, void* arg)
{
    char (*names)[MAX_STATION_NAME_LEN] = (char (*)[MAX_STATION_NAME_LEN])arg;
    u16 hash1 = *(u16*)h1;
    u16 hash2 = *(u16*)h2;
    return strcmp(names[hash1], names[hash2]);
}

void MergeStations(Stations* stations, u32 numThreads, HashesArray hashes)
{
    Stations merged;
    for (u32 i = 0; i < hashes.curIdx; i++)
    {
        u16 hash = hashes.data[i];
        // this is completely fucked
        // the hash tables are not the same...
        if (stations[0].data[hash].occurrences == 0)
        {
            continue;
        }
        
        s16 max = stations[0].data[hash].max;
        s16 min = stations[0].data[hash].min;
        s32 total = stations[0].data[hash].total;
        u32 occurrences = stations[0].data[hash].occurrences;
        for (u32 threadIdx = 1; threadIdx < numThreads; threadIdx++)
        {
            max = max < stations[threadIdx].data[hash].max ? stations[threadIdx].data[hash].max : max;
            min = stations[threadIdx].data[hash].min < min ? stations[threadIdx].data[hash].min : min;
            total += stations[threadIdx].data[hash].total;
            occurrences += stations[threadIdx].data[hash].occurrences;
        }

        merged.data[hash].max = max;
        merged.data[hash].min = min;
        merged.data[hash].total = total;
        merged.data[hash].occurrences = occurrences;
        strncpy(merged.names[hash], stations[0].names[hash], MAX_STATION_NAME_LEN);
    }

    qsort_r(hashes.data, hashes.curIdx, sizeof(u16), CompareStationNames, merged.names);
    PrintStationData(merged, hashes);
}

int main(int argc, char** argv)
{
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
    u64 fileSize = GetFileSize(argv[1]);
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0)
    {
        fprintf(stderr, "open file failed\n");
    }

    u8* buf = (u8*)mmap(NULL, fileSize, PROT_READ, MAP_PRIVATE, fd, 0);
    u64 splitIndices[MAX_THREADS+1];
    NWaySplitNumber(fileSize, splitIndices, numThreads);
    MoveSplitsToNewlines(buf, splitIndices, numThreads);
    
    ParseStdLibStations = new Stations[numThreads]();
    pthread_t threads[MAX_THREADS];
    ThreadParams1BRC params[MAX_THREADS];
    for (u32 i = 0; i < numThreads; i++)
    {
        u64 blockSize = splitIndices[i+1] - splitIndices[i];

        params[i].threadIdx = i;
        params[i].buf = buf + splitIndices[i];
        params[i].count = blockSize;
        posix_fadvise(fd, splitIndices[i], blockSize, POSIX_FADV_WILLNEED);
        pthread_create(&threads[i], nullptr, ThreadEntry1BRCStdLibOptimized, &params[i]);
    }

    for (u32 i = 0; i < numThreads; i++)
    {
        pthread_join(threads[i], nullptr);
    }
    MergeStations(ParseStdLibStations, numThreads, stdLibHashes);
    delete[] ParseStdLibStations;
    munmap(buf, fileSize);
    close(fd);
}