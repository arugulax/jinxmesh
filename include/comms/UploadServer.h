#pragma once

#include <cstdint>
#include <string>

class IStorage;

/**
 * Takes files from a web browser and writes them to the storage.
 *
 * One page, no threads: poll() is called from the user interface and does a slice of work. A few
 * connections may send their requests at once, one file arrives at a time. Whoever opens the page
 * needs the six digits shown on the device, and each computer that gives them is let in by a yes on
 * the device. Plain HTTP: the code and the files cross the network unencrypted.
 */
class UploadServer
{
  public:
    static constexpr uint16_t c_port = 8080;

    explicit UploadServer(IStorage &storage);
    ~UploadServer();

    // work for at most budget milliseconds
    void poll(uint32_t budget);

    const char *code(void) const;
    // a file is arriving right now
    bool busy(void) const;
    // too many wrong codes: no code is taken until some are forgiven
    bool locked(void) const;
    // address of a computer that gave the right code and waits for a yes on the device; empty when none
    std::string asking(void) const;
    // the answer for that computer, kept for the rest of this session
    void answer(const std::string &address, bool yes);
    // path of the file that is arriving or arrived last
    const std::string &file(void) const;
    uint64_t received(void) const;
    uint64_t expected(void) const;
    uint32_t saved(void) const;
    uint32_t failed(void) const;

  private:
    struct Impl;
    Impl *impl;
};
