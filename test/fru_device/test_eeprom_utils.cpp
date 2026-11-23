// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors

#include "fru_device/eeprom_utils.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr int invalidEepromFd = -42;
const std::filesystem::path testEepromPath = "test-eeprom";
} // namespace

class WriteEepromFileTest : public testing::Test
{
  public:
    static inline int eepromFd = -1;
    static inline ssize_t writeResult = 0;
    static inline size_t writeCalls = 0;
    static inline bool failStat = false;
    static inline std::vector<uint8_t> writtenData;

  protected:
    void SetUp() override
    {
        file.reset(std::tmpfile());
        ASSERT_NE(file, nullptr);
        eepromFd = fileno(file.get());
        ASSERT_GE(eepromFd, 0);
        ASSERT_EQ(ftruncate(eepromFd, 8), 0);
        writeCalls = 0;
        failStat = false;
        writtenData.clear();
    }

    void TearDown() override
    {
        eepromFd = -1;
    }

    static void checkWrite(ssize_t result, bool expected, off_t offset = 0)
    {
        const std::vector<uint8_t> fru{0x01, 0x02, 0x03, 0x04};
        writeResult = result;
        EXPECT_EQ(writeEepromFile(eepromFd, testEepromPath, offset, fru),
                  expected ? EepromWriteResult::success
                           : EepromWriteResult::writeError);
        EXPECT_EQ(writeCalls, 1);
        EXPECT_EQ(writtenData, fru);
        EXPECT_EQ(lseek(eepromFd, 0, SEEK_CUR), offset);
    }

  private:
    struct CloseFile
    {
        void operator()(std::FILE* stream) const
        {
            std::fclose(stream);
        }
    };
    std::unique_ptr<std::FILE, CloseFile> file;
};

extern "C" ssize_t realWrite(int fd, const void* data,
                             size_t count) asm("__real_write");
extern "C" ssize_t wrapWrite(int fd, const void* data,
                             size_t count) asm("__wrap_write");

extern "C" ssize_t wrapWrite(int fd, const void* data, size_t count)
{
    if (fd != WriteEepromFileTest::eepromFd && fd != invalidEepromFd)
    {
        return realWrite(fd, data, count);
    }
    ++WriteEepromFileTest::writeCalls;
    const std::span bytes(static_cast<const uint8_t*>(data), count);
    WriteEepromFileTest::writtenData.assign(bytes.begin(), bytes.end());
    if (WriteEepromFileTest::writeResult < 0)
    {
        errno = EIO;
    }
    return WriteEepromFileTest::writeResult;
}

extern "C" int realFstat(int fd, struct stat* info) asm("__real_fstat64");
extern "C" int wrapFstat(int fd, struct stat* info) asm("__wrap_fstat64");

extern "C" int wrapFstat(int fd, struct stat* info)
{
    if (fd == WriteEepromFileTest::eepromFd && WriteEepromFileTest::failStat)
    {
        errno = EIO;
        return -1;
    }
    return realFstat(fd, info);
}

TEST_F(WriteEepromFileTest, FullWriteAtCapacitySucceeds)
{
    checkWrite(4, true, 4);
}

TEST_F(WriteEepromFileTest, WriteExceedingCapacityIsNotAttempted)
{
    const std::array<uint8_t, 4> fru{1, 2, 3, 4};
    EXPECT_EQ(writeEepromFile(eepromFd, testEepromPath, 5, fru),
              EepromWriteResult::writeError);
    EXPECT_EQ(writeEepromFile(eepromFd, testEepromPath, 9, fru),
              EepromWriteResult::writeError);
    EXPECT_EQ(writeCalls, 0);
}

TEST_F(WriteEepromFileTest, UnknownCapacityAllowsWrite)
{
    ASSERT_EQ(ftruncate(eepromFd, 0), 0);
    checkWrite(4, true, 4);
}

TEST_F(WriteEepromFileTest, StatErrorPreventsWrite)
{
    const std::array<uint8_t, 4> fru{1, 2, 3, 4};
    failStat = true;
    EXPECT_EQ(writeEepromFile(eepromFd, testEepromPath, 0, fru),
              EepromWriteResult::writeError);
    EXPECT_EQ(writeCalls, 0);
}

TEST_F(WriteEepromFileTest, SeekErrorPreventsWrite)
{
    const std::array<uint8_t, 4> fru{1, 2, 3, 4};
    EXPECT_EQ(writeEepromFile(eepromFd, testEepromPath, -1, fru),
              EepromWriteResult::seekError);
    EXPECT_EQ(writeCalls, 0);
}

TEST_F(WriteEepromFileTest, ShortWriteFailsWithoutRetry)
{
    checkWrite(3, false);
}

TEST_F(WriteEepromFileTest, ZeroWriteFailsWithoutRetry)
{
    checkWrite(0, false);
}

TEST_F(WriteEepromFileTest, WriteErrorFails)
{
    checkWrite(-1, false);
}
