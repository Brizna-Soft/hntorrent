#pragma once

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/storage_defs.hpp>

namespace pt::BitTorrent
{
    inline void ApplyStoragePolicy(libtorrent::add_torrent_params& params)
    {
#ifdef _WIN32
        // Random writes into large sparse files can exhaust NTFS's extent metadata
        // (Windows error 665), even with plenty of free space. Reserve each file
        // in full, including when old resume data requests sparse allocation.
        params.storage_mode = libtorrent::storage_mode_allocate;
#else
        (void)params;
#endif
    }
}
