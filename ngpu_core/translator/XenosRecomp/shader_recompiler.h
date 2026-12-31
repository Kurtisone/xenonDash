#pragma once

#include <unordered_set>

#include "shader.h"
#include "shader_code.h"

struct StringBuffer
{
    std::string out;

    template<class... Args>
    void print(fmt::format_string<Args...> fmt, Args&&... args)
    {
        fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
    }

    template<class... Args>
    void println(fmt::format_string<Args...> fmt, Args&&... args)
    {
        fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
        out += '\n';
    }
};

struct ShaderRecompiler : StringBuffer
{
    uint32_t indentation = 0;
    bool isPixelShader = false;
    std::string invalidReason;   // cause lisible de `invalid`
    bool invalid = false;   // conteneur incohérent (table de définitions hors bornes) : le shader est écarté par l'appelant
    bool usesMemoryExport = false;
    bool writesVertexExport = false;
    bool usesDiscard = false;
    bool memExportExt = false;  // export memoire (eA/eM) : rendu natif des Dashboards (XENOS_RECOMP_NGPU)
    bool ngpuExt = false;       // XENOS_RECOMP_NGPU : constantes partagees de ngpu_core (export memoire, transformation VTE)
    const uint8_t* constantTableData = nullptr;
    std::unordered_map<uint32_t, VertexElement> vertexElements;
    // vfetch indexés par un registre autre que l'indice du sommet (r0) : adresse -> rang de l'élément
    // dans le header (entrée de la table des fetchs indexés des constantes partagées).
    std::unordered_map<uint32_t, uint32_t> indexedElements;
    bool vertexIndexInput = false;  // r0.x = indice du sommet (SV_VertexID) : le shader en calcule d'autres
    // vfetch non declare (rendu natif ngpu) : emplacement et pas du dernier vfetch complet, repris par les mini-fetch.
    uint32_t rawFetchSlot = 0, rawFetchStride = 0;
    std::unordered_map<uint32_t, std::string> interpolators;
    std::unordered_map<uint32_t, const ConstantInfo*> float4Constants;
    // Registers given literal values by the definition table (local cN).
    std::unordered_set<uint32_t> float4Definitions;
    std::unordered_map<uint32_t, const char*> boolConstants;
    std::unordered_map<uint32_t, const char*> samplers;
    std::unordered_map<uint32_t, uint32_t> ifEndLabels;
    uint32_t specConstantsMask = 0;
    uint32_t pixelOutputs = 0;  // PIXEL_SHADER_OUTPUT_* : declarees par l'en-tete ou ecrites par le microcode

#ifdef UNLEASHED_RECOMP
    bool hasMtxProjection = false;
    bool hasMtxPrevInvViewProjection = false;
#endif

    void indent()
    {
        for (uint32_t i = 0; i < indentation; i++)
            out += '\t';
    }

    void printDstSwizzle(uint32_t dstSwizzle, bool operand);
    void printDstSwizzle01(const std::string& dstRegister, uint32_t dstSwizzle);

    void recompile(const VertexFetchInstruction& instr, uint32_t address);
    void recompile(const TextureFetchInstruction& instr, bool bicubic);
    void recompile(const AluInstruction& instr);

    void recompile(const uint8_t* shaderData, const std::string_view& include);
};
