#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

#include <libtorrent/alert_types.hpp>
#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/torrent_status.hpp>
#include <libtorrent/write_resume_data.hpp>

#include "../src/picotorrent/bittorrent/storagepolicy.hpp"

namespace fs = std::filesystem;
namespace lt = libtorrent;
using namespace std::chrono_literals;

static void require(bool value, char const* message)
{
    if (!value) throw std::runtime_error(message);
}

static lt::settings_pack localSettings()
{
    lt::settings_pack settings;
    settings.set_str(lt::settings_pack::listen_interfaces, "127.0.0.1:0");
    settings.set_bool(lt::settings_pack::enable_dht, false);
    settings.set_bool(lt::settings_pack::enable_lsd, false);
    settings.set_bool(lt::settings_pack::enable_upnp, false);
    settings.set_bool(lt::settings_pack::enable_natpmp, false);
    settings.set_bool(lt::settings_pack::enable_outgoing_utp, false);
    settings.set_bool(lt::settings_pack::enable_incoming_utp, false);
    settings.set_int(lt::settings_pack::alert_mask,
        lt::alert::error_notification | lt::alert::storage_notification | lt::alert::status_notification);
    return settings;
}

static void checkAllocation(fs::path const& file, std::int64_t expected)
{
    DWORD attrs = GetFileAttributesW(file.c_str());
    require(attrs != INVALID_FILE_ATTRIBUTES, "No se ha creado el archivo de prueba");
    require(!(attrs & FILE_ATTRIBUTE_SPARSE_FILE), "El archivo nuevo sigue siendo disperso");
    HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, 0, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "No se pudo comprobar el espacio reservado");
    FILE_STANDARD_INFO info{};
    BOOL ok = GetFileInformationByHandleEx(handle, FileStandardInfo, &info, sizeof(info));
    CloseHandle(handle);
    require(ok != FALSE, "No se pudo leer el espacio reservado");
    require(info.AllocationSize.QuadPart >= expected, "No se ha reservado el archivo completo");
}

static void prepare(lt::add_torrent_params& params)
{
    // Simulate a fresh torrent and old resume data that both request sparse files.
    params.storage_mode = lt::storage_mode_sparse;
    pt::BitTorrent::ApplyStoragePolicy(params);
    require(params.storage_mode == lt::storage_mode_allocate, "La política no corrige el modo disperso");
    params.flags &= ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed);
}

int main()
{
    fs::path root;
    bool created = false;
    try
    {
        root = fs::temp_directory_path() / ("HNTorrent-storage-test-" + std::to_string(GetCurrentProcessId())
            + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        created = fs::create_directory(root);
        require(created, "La carpeta de prueba ya existe");
        fs::create_directory(root / "seed");
        fs::create_directory(root / "download");
        constexpr std::int64_t size = 32 * 1024 * 1024;
        {
            std::ofstream output(root / "seed" / "payload.bin", std::ios::binary);
            std::vector<char> data(1024 * 1024);
            for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>((i * 31 + i / 251) % 251);
            for (int i = 0; i < 32; ++i) output.write(data.data(), static_cast<std::streamsize>(data.size()));
            require(output.good(), "No se pudo preparar el contenido de prueba");
        }
        lt::file_storage files;
        files.add_file("payload.bin", size);
        lt::create_torrent creator(files, 64 * 1024, lt::create_torrent::v1_only);
        creator.set_priv(true);
        lt::error_code ec;
        lt::set_piece_hashes(creator, (root / "seed").string(), ec);
        require(!ec, "No se pudieron calcular las piezas de prueba");
        std::vector<char> metadata;
        lt::bencode(std::back_inserter(metadata), creator.generate());
        auto torrent = std::make_shared<lt::torrent_info>(metadata.data(), static_cast<int>(metadata.size()));
        {
            lt::session seed(localSettings());
            lt::add_torrent_params seedParams;
            seedParams.ti = torrent;
            seedParams.save_path = (root / "seed").string();
            seedParams.flags |= lt::torrent_flags::seed_mode;
            prepare(seedParams);
            seed.add_torrent(seedParams, ec);
            require(!ec, "No se pudo abrir el origen local de prueba");
            for (int i = 0; i < 200 && seed.listen_port() == 0; ++i) std::this_thread::sleep_for(25ms);
            require(seed.listen_port() != 0, "No se pudo preparar la conexión local");
            const lt::tcp::endpoint peer(lt::address_v4::loopback(), seed.listen_port());

            lt::add_torrent_params saved;
            bool haveResume = false;
            {
                lt::session download(localSettings());
                lt::add_torrent_params params;
                params.ti = torrent;
                params.save_path = (root / "download").string();
                params.download_limit = 8 * 1024 * 1024;
                prepare(params);
                auto handle = download.add_torrent(params, ec);
                require(!ec, "No se pudo iniciar la descarga de prueba");
                handle.connect_peer(peer);
                auto deadline = std::chrono::steady_clock::now() + 45s;
                bool requested = false;
                while (std::chrono::steady_clock::now() < deadline && !haveResume)
                {
                    auto status = handle.status();
                    require(!status.errc, "Falló la escritura de la descarga de prueba");
                    if (!requested && status.total_done >= size / 8)
                    {
                        checkAllocation(root / "download" / "payload.bin", size);
                        handle.pause();
                        handle.save_resume_data(lt::torrent_handle::flush_disk_cache | lt::torrent_handle::save_info_dict);
                        requested = true;
                    }
                    std::vector<lt::alert*> alerts;
                    download.pop_alerts(&alerts);
                    for (auto alert : alerts)
                    {
                        if (auto resume = lt::alert_cast<lt::save_resume_data_alert>(alert))
                        {
                            saved = resume->params;
                            haveResume = true;
                        }
                        require(!lt::alert_cast<lt::save_resume_data_failed_alert>(alert), "No se guardó el progreso de prueba");
                    }
                    std::this_thread::sleep_for(25ms);
                }
                require(haveResume && saved.have_pieces.count() > 0, "No se conservó el progreso de prueba");
            }
            {
                lt::session resumed(localSettings());
                prepare(saved);
                auto handle = resumed.add_torrent(saved, ec);
                require(!ec, "No se pudo reanudar la descarga de prueba");
                handle.connect_peer(peer);
                auto deadline = std::chrono::steady_clock::now() + 45s;
                while (std::chrono::steady_clock::now() < deadline && !handle.status().is_seeding)
                {
                    require(!handle.status().errc, "Falló la descarga reanudada");
                    std::this_thread::sleep_for(25ms);
                }
                require(handle.status().is_seeding, "La descarga reanudada no terminó a tiempo");
                checkAllocation(root / "download" / "payload.bin", size);
            }
        }
        // Both sessions have released their file handles before the comparison.
        std::ifstream original(root / "seed" / "payload.bin", std::ios::binary);
        std::ifstream result(root / "download" / "payload.bin", std::ios::binary);
        require(std::equal(std::istreambuf_iterator<char>(original), std::istreambuf_iterator<char>(),
            std::istreambuf_iterator<char>(result), std::istreambuf_iterator<char>()), "El contenido descargado cambió");
        original.close();
        result.close();
        fs::remove_all(root);
        std::cout << "APROBADO: reserva completa, reanudación y contenido comprobados por conexión local.\n";
        return 0;
    }
    catch (std::exception const& error)
    {
        // Leave a failed fixture for inspection; never touch downloaded user files.
        std::cerr << "FALTA: " << error.what() << '\n';
        return 1;
    }
}
