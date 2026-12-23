#include "shader.h"
#include "shader_recompiler.h"
#include "dxc_compiler.h"

// Fichier illisible : pointeur nul, taille 0 (l'appelant decide).
static std::unique_ptr<uint8_t[]> readAllBytes(const char* filePath, size_t& fileSize)
{
    fileSize = 0;
    FILE* file = fopen(filePath, "rb");
    if (file == nullptr)
        return nullptr;
    fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    auto data = std::make_unique<uint8_t[]>(size > 0 ? size : 0);
    if (size > 0)
        fileSize = fread(data.get(), 1, size, file);
    fclose(file);
    return data;
}

// Disque plein : rien ne reste plutot qu'un fichier coupe, que l'etape suivante prendrait pour un resultat.
static bool writeAllBytes(const char* filePath, const void* data, size_t dataSize)
{
    FILE* file = fopen(filePath, "wb");
    if (file == nullptr)
        return false;
    const bool written = fwrite(data, 1, dataSize, file) == dataSize;
    if (fclose(file) == 0 && written)
        return true;
    remove(filePath);
    return false;
}

static int writeOutput(const char* filePath, const std::string& text)
{
    if (writeAllBytes(filePath, text.data(), text.size()))
        return 0;
    fmt::println(stderr, "XenosRecomp : écriture impossible (disque plein ?) : {}", filePath);
    return 1;
}

// Compressed cache as `<output>.<name>.bin` pulled in with #embed: as decimal text, 40 MB of SPIR-V was a 130 MB source file clang
// parsed for over a minute. The hash is there for compiler caches that do not follow #embed.
static bool embedArray(StringBuffer& f, const char* output, const char* arrayName, const std::vector<uint8_t>& data)
{
    const std::string path = fmt::format("{}.{}.bin", output, arrayName);
    if (!writeAllBytes(path.c_str(), data.data(), data.size()))
    {
        fmt::println(stderr, "XenosRecomp : écriture impossible (disque plein ?) : {}", path);
        return false;
    }
    f.println("// {:016X}", XXH3_64bits(data.data(), data.size()));
    f.println("const uint8_t {}[] = {{", arrayName);
    f.println("#embed \"{}\" if_empty(0)", std::filesystem::path(path).filename().string());
    f.println("}};");
    return true;
}

struct RecompiledShader
{
    uint8_t* data = nullptr;
    size_t dataSize = 0;   // conteneur entier (cle du cache disque : le microcode seul ne determine pas la traduction)
    IDxcBlob* dxil = nullptr;
    std::vector<uint8_t> spirv;
    uint32_t specConstantsMask = 0;
};

int main(int argc, char** argv)
{
#ifndef XENOS_RECOMP_INPUT
    if (argc < 4)
    {
        printf("Usage: XenosRecomp [input path] [output path] [shader common header file path]");
        return 0;
    }
#endif

    const char* input =
#ifdef XENOS_RECOMP_INPUT 
        XENOS_RECOMP_INPUT
#else
        argv[1]
#endif
    ;

    const char* output =
#ifdef XENOS_RECOMP_OUTPUT 
        XENOS_RECOMP_OUTPUT
#else
        argv[2]
#endif
        ;
    
    const char* includeInput =
#ifdef XENOS_RECOMP_INCLUDE_INPUT
        XENOS_RECOMP_INCLUDE_INPUT
#else
        argv[3]
#endif
        ;

    size_t includeSize = 0;
    auto includeData = readAllBytes(includeInput, includeSize);
    if (includeSize == 0)
    {
        fmt::println(stderr, "XenosRecomp : en-tête commun illisible : {}", includeInput);
        return 1;
    }
    std::string_view include(reinterpret_cast<const char*>(includeData.get()), includeSize);

    if (std::filesystem::is_directory(input))
    {
        std::vector<std::unique_ptr<uint8_t[]>> files;
        std::map<XXH64_hash_t, RecompiledShader> shaders;

        // Ordre deterministe : plusieurs conteneurs peuvent avoir le meme microcode mais des traductions differentes (en-tete,
        // table de constantes) et seul le premier lu est garde. Les conteneurs synthetiques (`raw_*`, microcode trouve sans
        // en-tete ni table de constantes) passent apres les conteneurs reels ; sinon l'ordre du repertoire decidait.
        std::vector<std::filesystem::path> inputFiles;
        for (auto& file : std::filesystem::recursive_directory_iterator(input))
        {
            if (!std::filesystem::is_directory(file))
                inputFiles.push_back(file.path());
        }
        std::sort(inputFiles.begin(), inputFiles.end(), [](const auto& l, const auto& r)
            {
                bool lraw = l.filename().string().rfind("raw_", 0) == 0;
                bool rraw = r.filename().string().rfind("raw_", 0) == 0;
                return lraw != rraw ? rraw : l < r;
            });

        for (auto& filePath : inputFiles)
        {
            size_t fileSize = 0;
            auto fileData = readAllBytes(filePath.string().c_str(), fileSize);
            bool foundAny = false;

            for (size_t i = 0; fileSize > sizeof(ShaderContainer) && i < fileSize - sizeof(ShaderContainer) - 1;)
            {
                auto shaderContainer = reinterpret_cast<const ShaderContainer*>(fileData.get() + i);
                // Sur 64 bits, et au moins l'en-tete : des tailles nulles n'avanceraient jamais.
                size_t dataSize = size_t(shaderContainer->virtualSize) + shaderContainer->physicalSize;

                if ((shaderContainer->flags & 0xFFFFFF00) == 0x102A1100 &&
                    dataSize >= sizeof(ShaderContainer) &&
                    dataSize <= (fileSize - i) &&
                    ((shaderContainer->field1C == 0 && shaderContainer->field20 == 0) ||
                     getenv("XENOS_RECOMP_MICROCODE_KEY") != nullptr))
                {
                    // XENOS_RECOMP_MICROCODE_KEY: key shaders by their microcode
                    // (shader->size bytes at virtualSize + physicalOffset)
                    // instead of the whole container, for games whose
                    // containers are patched in memory after loading.
                    XXH64_hash_t hash;
                    if (getenv("XENOS_RECOMP_MICROCODE_KEY") != nullptr)
                    {
                        auto shaderInfo = reinterpret_cast<const Shader*>(fileData.get() + i + shaderContainer->shaderOffset);
                        if (shaderContainer->shaderOffset + sizeof(Shader) > shaderContainer->virtualSize ||
                            size_t(shaderContainer->virtualSize) + shaderInfo->physicalOffset + shaderInfo->size > dataSize)
                        {
                            i += sizeof(uint32_t);
                            continue;
                        }
                        size_t microcodeOffset = size_t(shaderContainer->virtualSize) + shaderInfo->physicalOffset;
                        hash = XXH3_64bits(fileData.get() + i + microcodeOffset, shaderInfo->size);
                    }
                    else
                    {
                        hash = XXH3_64bits(shaderContainer, dataSize);
                    }
                    auto shader = shaders.try_emplace(hash);
                    if (shader.second)
                    {
                        shader.first->second.data = fileData.get() + i;
                        shader.first->second.dataSize = dataSize;
                        foundAny = true;
                    }

                    i += dataSize;
                }
                else
                {
                    i += sizeof(uint32_t);
                }
            }

            if (foundAny)
                files.emplace_back(std::move(fileData));
        }

        std::atomic<uint32_t> progress = 0;

        // std::execution::par_unseq est sequentiel sans TBB (libstdc++) : pool de threads explicite, un shader a la fois par
        // thread (XENOS_RECOMP_THREADS pour borner, defaut = coeurs). Les objets thread_local vivent le temps du thread.
        std::vector<std::pair<const XXH64_hash_t, RecompiledShader>*> work;
        work.reserve(shaders.size());
        for (auto& entry : shaders)
            work.push_back(&entry);

        // XENOS_RECOMP_CACHE_DIR : cache disque par shader (<microcode>_<conteneur>.s = masque de specialisation u32 + SPIR-V smol-v ;
        // <microcode>_<conteneur>.x = shader ecarte). L'appelant nomme le repertoire d'apres le binaire, shader_common.h et les modes
        // (MICROCODE_KEY, NGPU) : un shader deja traduit n'est pas retraduit entre deux constructions.
        const char* cacheDirEnv = getenv("XENOS_RECOMP_CACHE_DIR");
        std::filesystem::path cacheDir = cacheDirEnv != nullptr ? cacheDirEnv : "";
        if (cacheDirEnv != nullptr)
            std::filesystem::create_directories(cacheDir);
        std::atomic<uint32_t> cacheHits = 0;

        auto processShader = [&](auto& hashShaderPair)
            {
                auto& shader = hashShaderPair.second;
                std::filesystem::path cacheFile, cacheNeg;
                if (cacheDirEnv != nullptr)
                {
                    cacheFile = cacheDir / fmt::format("{:016X}_{:016X}.s", hashShaderPair.first, XXH3_64bits(shader.data, shader.dataSize));
                    cacheNeg = cacheDir / fmt::format("{:016X}_{:016X}.x", hashShaderPair.first, XXH3_64bits(shader.data, shader.dataSize));
                    if (std::filesystem::exists(cacheNeg))
                    {
                        ++cacheHits;
                        return;
                    }
                    if (FILE* cf = fopen(cacheFile.string().c_str(), "rb"))
                    {
                        uint32_t mask = 0;
                        std::vector<uint8_t> blob;
                        uint8_t buf[65536];
                        size_t n = fread(&mask, 1, sizeof(mask), cf) == sizeof(mask) ? 1 : 0;
                        while (n != 0 && (n = fread(buf, 1, sizeof(buf), cf)) > 0)
                            blob.insert(blob.end(), buf, buf + n);
                        fclose(cf);
                        if (!blob.empty())
                        {
                            shader.specConstantsMask = mask;
                            shader.spirv = std::move(blob);
                            ++cacheHits;
                            return;
                        }
                    }
                }
                auto writeCache = [&](bool ok)
                    {
                        if (cacheDirEnv == nullptr)
                            return;
                        auto tmp = (ok ? cacheFile : cacheNeg).string() + fmt::format(".{}.tmp", std::hash<std::thread::id>{}(std::this_thread::get_id()));
                        if (FILE* cf = fopen(tmp.c_str(), "wb"))
                        {
                            bool written = true;
                            if (ok)
                            {
                                written = fwrite(&shader.specConstantsMask, 1, sizeof(uint32_t), cf) == sizeof(uint32_t) &&
                                    fwrite(shader.spirv.data(), 1, shader.spirv.size(), cf) == shader.spirv.size();
                            }
                            written = fclose(cf) == 0 && written;
                            std::error_code ec;
                            if (written)
                                std::filesystem::rename(tmp, ok ? cacheFile : cacheNeg, ec);
                            else  // disque plein : un SPIR-V coupe serait relu a chaque construction suivante
                                std::filesystem::remove(tmp, ec);
                        }
                    };

                thread_local ShaderRecompiler recompiler;
                recompiler = {};
                recompiler.recompile(shader.data, include);
                if (recompiler.invalid)
                {
                    fmt::println("XenosRecomp : shader 0x{:X} ignoré (conteneur incohérent{}{})", hashShaderPair.first,
                    recompiler.invalidReason.empty() ? "" : " : ", recompiler.invalidReason);
                    writeCache(false);
                    return;
                }

                // XENOS_RECOMP_HLSL_DIR : écrit la traduction de chaque shader (<clé>_ps|vs.hlsl) et ne compile rien (`xd jeu <jeu> shader`).
                if (const char* hlslDir = getenv("XENOS_RECOMP_HLSL_DIR"))
                {
                    auto path = std::filesystem::path(hlslDir) / fmt::format("{:016X}_{}.hlsl", hashShaderPair.first, recompiler.isPixelShader ? "ps" : "vs");
                    writeAllBytes(path.string().c_str(), recompiler.out.data(), recompiler.out.size());
                    return;
                }

                shader.specConstantsMask = recompiler.specConstantsMask;

                thread_local DxcCompiler dxcCompiler;

#ifdef XENOS_RECOMP_DXIL
                shader.dxil = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, recompiler.specConstantsMask != 0, false);
                assert(shader.dxil != nullptr);
                assert(*(reinterpret_cast<uint32_t *>(shader.dxil->GetBufferPointer()) + 1) != 0 && "DXIL was not signed properly!");
#endif

                bool refused = false;
                IDxcBlob* spirv = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, false, true, &refused);
                if (spirv == nullptr)
                {
                    // Un shader que DXC refuse ne doit pas faire tomber tout le cache : il est écarté (le jeu journalise
                    // « not in the shader cache » et saute le dessin), les autres restent servis.
                    fmt::println("XenosRecomp : shader 0x{:X} ignoré (compilation DXC en échec)", hashShaderPair.first);
                    if (refused)  // pas une panne passagere (memoire) : inutile de le reessayer
                        writeCache(false);
                    return;
                }

                bool result = smolv::Encode(spirv->GetBufferPointer(), spirv->GetBufferSize(), shader.spirv, smolv::kEncodeFlagStripDebugInfo);
                assert(result);

                spirv->Release();
                writeCache(true);

                size_t currentProgress = ++progress;
                if ((currentProgress % 10) == 0 || (currentProgress == shaders.size() - 1))
                    fmt::println("Recompiling shaders... {}%", currentProgress / float(shaders.size()) * 100.0f);
            };

        {
            unsigned threadCount = std::max(1u, std::thread::hardware_concurrency());
            if (const char* env = getenv("XENOS_RECOMP_THREADS"))
                threadCount = std::max(1, atoi(env));
            threadCount = std::min<size_t>(threadCount, std::max<size_t>(1, work.size()));

            std::atomic<size_t> next = 0;
            std::vector<std::thread> pool;
            for (unsigned t = 0; t < threadCount; ++t)
            {
                pool.emplace_back([&]()
                    {
                        for (size_t i; (i = next++) < work.size();)
                            processShader(*work[i]);
                    });
            }
            for (auto& th : pool)
                th.join();
        }

        if (cacheDirEnv != nullptr)
            fmt::println("Cache disque : {} shaders reutilises sur {}", cacheHits.load(), shaders.size());

        fmt::println("Creating shader cache...");

        StringBuffer f;
        f.println("#include \"shader_cache.h\"");
        f.println("#pragma clang diagnostic ignored \"-Wc23-extensions\"");
        f.println("ShaderCacheEntry g_shaderCacheEntries[] = {{");

        std::vector<uint8_t> dxil;
        std::vector<uint8_t> spirv;

        size_t emittedEntries = 0;   // la table ne contient que les shaders compiles : le compteur doit en dire autant

        for (auto& [hash, shader] : shaders)
        {
            if (shader.spirv.empty())
                continue;   // écarté plus haut (échec DXC)

            ++emittedEntries;

            f.println("\t{{ 0x{:X}, {}, {}, {}, {}, {} }},",
                hash, dxil.size(), (shader.dxil != nullptr) ? shader.dxil->GetBufferSize() : 0, spirv.size(), shader.spirv.size(), shader.specConstantsMask);

            if (shader.dxil != nullptr)
            {
                dxil.insert(dxil.end(), reinterpret_cast<uint8_t *>(shader.dxil->GetBufferPointer()),
                    reinterpret_cast<uint8_t *>(shader.dxil->GetBufferPointer()) + shader.dxil->GetBufferSize());
            }
            
            spirv.insert(spirv.end(), shader.spirv.begin(), shader.spirv.end());
        }

        f.println("}};");

        fmt::println("Compressing DXIL cache...");

        int level = ZSTD_maxCLevel();

#ifdef XENOS_RECOMP_DXIL
        std::vector<uint8_t> dxilCompressed(ZSTD_compressBound(dxil.size()));
        dxilCompressed.resize(ZSTD_compress(dxilCompressed.data(), dxilCompressed.size(), dxil.data(), dxil.size(), level));

        if (!embedArray(f, output, "g_compressedDxilCache", dxilCompressed))
            return 1;
        f.println("const size_t g_dxilCacheCompressedSize = {};", dxilCompressed.size());
        f.println("const size_t g_dxilCacheDecompressedSize = {};", dxil.size());
#endif

        fmt::println("Compressing SPIRV cache...");

        // XENOS_RECOMP_NO_ZSTD: store the SPIR-V cache as is (equal compressed
        // and decompressed sizes), for hosts without zstd.
        std::vector<uint8_t> spirvCompressed;
        if (getenv("XENOS_RECOMP_NO_ZSTD") != nullptr)
        {
            spirvCompressed = spirv;
        }
        else
        {
            spirvCompressed.resize(ZSTD_compressBound(spirv.size()));
            spirvCompressed.resize(ZSTD_compress(spirvCompressed.data(), spirvCompressed.size(), spirv.data(), spirv.size(), level));
        }

        if (!embedArray(f, output, "g_compressedSpirvCache", spirvCompressed))
            return 1;

        f.println("const size_t g_spirvCacheCompressedSize = {};", spirvCompressed.size());
        f.println("const size_t g_spirvCacheDecompressedSize = {};", spirv.size());
        f.println("const size_t g_shaderCacheEntryCount = {};", emittedEntries);

        return writeOutput(output, f.out);
    }
    else
    {
        ShaderRecompiler recompiler;
        size_t fileSize;
        auto fileData = readAllBytes(input, fileSize);
        auto shaderContainer = reinterpret_cast<const ShaderContainer*>(fileData.get());
        if (fileSize < sizeof(ShaderContainer) || size_t(shaderContainer->virtualSize) + shaderContainer->physicalSize > fileSize)
        {
            fmt::println(stderr, "XenosRecomp : conteneur illisible ou coupé : {}", input);
            return 2;
        }
        recompiler.recompile(fileData.get(), include);
        if (recompiler.invalid)
        {
            fmt::println(stderr, "XenosRecomp : shader ignoré (conteneur incohérent{}{})", recompiler.invalidReason.empty() ? "" : " : ", recompiler.invalidReason);
            return 2;
        }
        return writeOutput(output, recompiler.out);
    }
}
