#include <set>
#include "shader_recompiler.h"
#include "shader_common.h"
#include "../../ngpu_core/src/vertex_index.h"

static constexpr char SWIZZLES[] = 
{ 
    'x',
    'y', 
    'z', 
    'w', 
    '0', 
    '1',
    '_',
    '_'
};

static constexpr const char* USAGE_TYPES[] =
{
    "float4", // POSITION
    "float4", // BLENDWEIGHT
    "uint4", // BLENDINDICES
    "uint4", // NORMAL
    "float4", // PSIZE
    "float4", // TEXCOORD
    "uint4", // TANGENT
    "uint4", // BINORMAL
    "float4", // TESSFACTOR
    "float4", // POSITIONT
    "float4", // COLOR
    "float4", // FOG
    "float4", // DEPTH
    "float4", // SAMPLE
};

static constexpr const char* USAGE_VARIABLES[] =
{
    "Position",
    "BlendWeight",
    "BlendIndices",
    "Normal",
    "PointSize",
    "TexCoord",
    "Tangent",
    "Binormal",
    "TessFactor",
    "PositionT",
    "Color",
    "Fog",
    "Depth",
    "Sample"
};

static constexpr const char* USAGE_SEMANTICS[] =
{
    "POSITION",
    "BLENDWEIGHT",
    "BLENDINDICES",
    "NORMAL",
    "PSIZE",
    "TEXCOORD",
    "TANGENT",
    "BINORMAL",
    "TESSFACTOR",
    "POSITIONT",
    "COLOR",
    "FOG",
    "DEPTH",
    "SAMPLE"
};

struct DeclUsageLocation
{
    DeclUsage usage;
    uint32_t usageIndex;
    uint32_t location;
};

// NOTE: These are specialized Vulkan locations for Unleashed Recompiled. Change as necessary. Likely not going to work with other games.
static constexpr DeclUsageLocation USAGE_LOCATIONS[] =
{
    { DeclUsage::Position, 0, 0 },
    { DeclUsage::Normal, 0, 1 },
    { DeclUsage::Tangent, 0, 2 },
    { DeclUsage::Binormal, 0, 3 },
    { DeclUsage::TexCoord, 0, 4 },
    { DeclUsage::TexCoord, 1, 5 },
    { DeclUsage::TexCoord, 2, 6 },
    { DeclUsage::TexCoord, 3, 7 },
    { DeclUsage::Color, 0, 8 },
    { DeclUsage::BlendIndices, 0, 9 },
    { DeclUsage::BlendWeight, 0, 10 },
    { DeclUsage::Color, 1, 11 },
    { DeclUsage::TexCoord, 4, 12 },
    { DeclUsage::TexCoord, 5, 13 },
    { DeclUsage::TexCoord, 6, 14 },
    { DeclUsage::TexCoord, 7, 15 },
    { DeclUsage::Position, 1, 15 },
    // TexCoord 8+ : les VS de maillages skinnés du Dashboard 13604 (920636B0 et consorts) déclarent
    // TEXCOORD8/9... — dxc refuse une signature mélangeant des entrées localisées et non localisées.
    // D'accord avec le côté hôte (ngpu_core/src/renderer.cpp, UsageLocation).
    { DeclUsage::TexCoord, 8, 16 },
    { DeclUsage::TexCoord, 9, 17 },
    { DeclUsage::TexCoord, 10, 18 },
    { DeclUsage::TexCoord, 11, 19 },
    // Position 2/3 : VS de Kinect Adventures! (1B3EFBE49C412B37 : POSITION1..3), meme raison.
    { DeclUsage::Position, 2, 20 },
    { DeclUsage::Position, 3, 21 },
    // Position 4 : 11 VS de Trials Fusion (data_shaders.pak ; 227B6B2BE638DB44 et 10 autres), meme raison.
    { DeclUsage::Position, 4, 22 },
    // TessFactor 0 : 3 VS de corps/tete d'avatar de BiometricSetup.xex (923B7EE9, 923B8489, 923B8C55), meme raison.
    { DeclUsage::TessFactor, 0, 23 },
    // Position 5..7 : 2 VS de Trials Fusion (58411401), meme raison.
    { DeclUsage::Position, 5, 24 },
    { DeclUsage::Position, 6, 25 },
    { DeclUsage::Position, 7, 26 },
};

static constexpr std::pair<DeclUsage, size_t> INTERPOLATORS[] =
{
    { DeclUsage::TexCoord, 0 },
    { DeclUsage::TexCoord, 1 },
    { DeclUsage::TexCoord, 2 },
    { DeclUsage::TexCoord, 3 },
    { DeclUsage::TexCoord, 4 },
    { DeclUsage::TexCoord, 5 },
    { DeclUsage::TexCoord, 6 },
    { DeclUsage::TexCoord, 7 },
    { DeclUsage::TexCoord, 8 },
    { DeclUsage::TexCoord, 9 },
    { DeclUsage::TexCoord, 10 },
    { DeclUsage::TexCoord, 11 },
    { DeclUsage::TexCoord, 12 },
    { DeclUsage::TexCoord, 13 },
    { DeclUsage::TexCoord, 14 },
    { DeclUsage::TexCoord, 15 },
    { DeclUsage::Color, 0 },
    { DeclUsage::Color, 1 }
};

// Interpolants dont la sémantique n'est pas TexCoord/Color (Kinect Adventures!, XDK 2.0.11775 : un VS exporte
// « Normal 0 » que le PS relit). Sur le GPU le lien se fait par numéro de registre ; ici il se fait par nom, donc
// VS et PS doivent ranger le même nom sous le même alias, choisi dans les TexCoord hauts des deux côtés.
static void CanonicalInterpolator(DeclUsage& usage, uint32_t& usageIndex)
{
    int32_t base;
    switch (usage)
    {
    case DeclUsage::Normal: base = 15; break;
    case DeclUsage::Tangent: base = 13; break;
    case DeclUsage::Binormal: base = 11; break;
    case DeclUsage::Color:
        if (usageIndex < 2)
            return;   // Color0 et Color1 sont des interpolants natifs
        base = 11;    // Color2 -> TexCoord9, Color3 -> TexCoord8
        break;
    default: return;
    }
    int32_t index = base - int32_t(usageIndex);
    if (index < 0)
        return;
    usage = DeclUsage::TexCoord;
    usageIndex = uint32_t(index);
}

static constexpr std::string_view TEXTURE_DIMENSIONS[] = 
{
    "2D",
    "3D", 
    "Cube" 
};

// GPR operand. Relative to the loop counter (bit 6 of an ALU source, *DestRelative, fetch *Am): r[n + aL], read through the
// array declared at //@GPR_ARRAY. Dropped, the shader silently read or wrote r[n].
static std::string Gpr(uint32_t reg, bool relative)
{
    return relative ? fmt::format("xeR[({} + aL) & 63]", reg) : fmt::format("r{}", reg);
}

// Whether the control flow can be written as nested blocks: no call, only forward conditional jumps, and every loop and jumped-over
// range strictly inside or outside one another. Otherwise the shader runs as a pc machine.
static bool isStructuredControlFlow(const std::vector<ControlFlowInstruction>& code)
{
    std::vector<std::pair<uint32_t, uint32_t>> loops, jumps;   // (start, end) and (jump, target)
    std::vector<uint32_t> open;
    for (uint32_t i = 0; i < code.size(); i++)
    {
        switch (code[i].opcode)
        {
        case ControlFlowOpcode::CondCall:
        case ControlFlowOpcode::Return:
            return false;
        case ControlFlowOpcode::LoopStart:
            open.push_back(i);
            break;
        case ControlFlowOpcode::LoopEnd:
            if (open.empty())
                return false;
            loops.emplace_back(open.back(), i);
            open.pop_back();
            break;
        case ControlFlowOpcode::CondJmp:
        {
            const auto& jump = code[i].condJmp;
            if (jump.isUnconditional || jump.direction || jump.address <= i || jump.address >= code.size())
                return false;
            jumps.emplace_back(i, uint32_t(jump.address));
            break;
        }
        }
    }

    for (const auto& [jump, target] : jumps)
    {
        for (const auto& [start, end] : loops)
        {
            if (!(target <= start || jump > end || (jump < start && target > end) || (jump > start && target <= end)))
                return false;
        }
        for (const auto& [other, otherTarget] : jumps)
        {
            if (jump < other && other < target && target < otherTarget)
                return false;
        }
    }

    return open.empty();
}

static FetchDestinationSwizzle getDestSwizzle(uint32_t dstSwizzle, uint32_t index)
{
    return FetchDestinationSwizzle((dstSwizzle >> (index * 3)) & 0x7);
}

void ShaderRecompiler::printDstSwizzle(uint32_t dstSwizzle, bool operand)
{
    for (size_t i = 0; i < 4; i++)
    {
        const auto swizzle = getDestSwizzle(dstSwizzle, i);
        if (swizzle >= FetchDestinationSwizzle::X && swizzle <= FetchDestinationSwizzle::W)
            out += SWIZZLES[operand ? uint32_t(swizzle) : i];
    }
}

void ShaderRecompiler::printDstSwizzle01(const std::string& dstRegister, uint32_t dstSwizzle)
{
    for (size_t i = 0; i < 4; i++)
    {
        const auto swizzle = getDestSwizzle(dstSwizzle, i);
        if (swizzle == FetchDestinationSwizzle::Zero)
        {
            indent();
            println("{}.{} = 0.0;", dstRegister, SWIZZLES[i]);
        }
        else if (swizzle == FetchDestinationSwizzle::One)
        {
            indent();
            println("{}.{} = 1.0;", dstRegister, SWIZZLES[i]);
        }
    }
}

void ShaderRecompiler::recompile(const VertexFetchInstruction& instr, uint32_t address)
{
    if (instr.isPredicated)
    {
        indent();
        println("if ({}p0)", instr.predicateCondition ? "" : "!");

        indent();
        out += "{\n";
        ++indentation;
    }

    const std::string dst = Gpr(instr.dstRegister, instr.dstRegisterAam);
    const std::string src = Gpr(instr.srcRegister, instr.srcRegisterAm);

    indent();
    print("{}.", dst);
    printDstSwizzle(instr.dstSwizzle, false);

    out += " = ";

    // vfetch indexé par un autre registre que l'indice du sommet (palette d'os des maillages skinnés) :
    // lecture en mémoire à base + (indice * pas + décalage) * 4, comme le matériel, au lieu d'une
    // entrée de sommet. L'hôte remplit la table (adresse, pas, format, décalage) d'après la fetch
    // constante et le microcode patché par D3D.
    if (auto indexed = indexedElements.find(address); indexed != indexedElements.end())
    {
        const std::string index = !ngpuExt ? fmt::format("{}.{}", src, SWIZZLES[instr.srcSwizzle & 3])
            : instr.isMiniFetch ? std::string("xeFetchIndex")
            : fmt::format("(xeFetchIndex = {}.{})", src, SWIZZLES[instr.srcSwizzle & 3]);
        print("xeIndexedVertexFetch({}, {}, {}).", indexed->second, index, instr.isIndexRounded ? "true" : "false");
        printDstSwizzle(instr.dstSwizzle, true);
        out += ";\n";
        printDstSwizzle01(dst, instr.dstSwizzle);
        if (instr.isPredicated)
        {
            --indentation;
            indent();
            out += "}\n";
        }
        return;
    }

    auto findResult = vertexElements.find(address);
    if (findResult == vertexElements.end() && ngpuExt)
    {
        // vfetch absent de l'en-tete (passe de classification de dashnui, PM4 brut) : lu en memoire comme le materiel, la fetch
        // constante (adresse, taille) venant du rendu natif (table par emplacement, xeRawVertexFetch) ; format, pas et decalage
        // dans l'instruction ; un mini-fetch reprend l'emplacement et le pas du dernier vfetch complet.
        if (!instr.isMiniFetch)
        {
            rawFetchSlot = instr.constIndex * 3 + instr.constIndexSelect;
            rawFetchStride = instr.stride;
        }
        const uint32_t flags = (instr.formatCompAll ? 1u : 0u) | (instr.numFormatAll ? 2u : 0u);
        // Indice : celui du dernier vfetch complet, saisi a son execution (le mini-fetch reprend l'adresse calculee par le
        // materiel, meme si le registre source a ete reecrit depuis, p. ex. par le vfetch complet lui-meme).
        static const bool oldMini = getenv("XENOS_RECOMP_OLD_MINI") != nullptr;  // essai A/B (diagnostic)
        const std::string index = oldMini ? fmt::format("{}.{}", src, SWIZZLES[instr.srcSwizzle & 3])
            : instr.isMiniFetch ? std::string("xeFetchIndex")
            : fmt::format("(xeFetchIndex = {}.{})", src, SWIZZLES[instr.srcSwizzle & 3]);
        print("xeRawVertexFetch({}, {}, {}, {}, {}, {}, {}, {}).", rawFetchSlot, index,
            instr.isIndexRounded ? "true" : "false", rawFetchStride, int32_t(instr.offset),
            uint32_t(instr.format), flags, int32_t(instr.expAdjust));
        printDstSwizzle(instr.dstSwizzle, true);
        out += ";\n";
        printDstSwizzle01(dst, instr.dstSwizzle);
        if (instr.isPredicated)
        {
            --indentation;
            indent();
            out += "}\n";
        }
        return;
    }
    if (findResult == vertexElements.end())
    {
        // Fetch constante que le header ne déclare pas (VS du Dashboard 13604) : le matériel
        // renverrait une donnée indéfinie pour un élément inexistant — on écrit zéro au lieu de
        // déréférencer end() (assert inopérant en Release, SIGSEGV mesuré le 2026-11-21).
        out += "0.0;\n";
        printDstSwizzle01(dst, instr.dstSwizzle);
        if (instr.isPredicated)
        {
            --indentation;
            indent();
            out += "}\n";
        }
        return;
    }
    assert(findResult != vertexElements.end());

    switch (findResult->second.usage)
    {
    case DeclUsage::Normal:
    case DeclUsage::Tangent:
    case DeclUsage::Binormal:
        specConstantsMask |= SPEC_CONSTANT_R11G11B10_NORMAL;
        print("tfetchR11G11B10(");
        break;

    case DeclUsage::TexCoord:
        print("tfetchTexcoord(g_SwappedTexcoords, ");
        break;
    }

    print("i{}{}", USAGE_VARIABLES[uint32_t(findResult->second.usage)], uint32_t(findResult->second.usageIndex));

    switch (findResult->second.usage)
    {
    case DeclUsage::Normal:
    case DeclUsage::Tangent:
    case DeclUsage::Binormal:
        out += ')';
        break;

    case DeclUsage::TexCoord:
        print(", {})", uint32_t(findResult->second.usageIndex));
        break;
    }

    out += '.';
    printDstSwizzle(instr.dstSwizzle, true);

    out += ";\n";

    printDstSwizzle01(dst, instr.dstSwizzle);

    if (instr.isPredicated)
    {
        --indentation;
        indent();
        out += "}\n";
    }
}

void ShaderRecompiler::recompile(const TextureFetchInstruction& instr, bool bicubic)
{
    const std::string dst = Gpr(instr.dstRegister, instr.dstRegisterAm);
    const std::string src = Gpr(instr.srcRegister, instr.srcRegisterAm);

    // getCompTexLOD (GetTextureComputedLod) : niveau de detail calcule d'une coordonnee 2D, pixel shader seulement (derivees) ; Trials Fusion
    // (memoire virtuelle de textures, shaders vtpagerequest) en deduit le niveau de page demande : ignoree, la demande etait uniforme.
    // setTexLOD (SetTextureLod, 0012) : niveau choisi par le shader (registre, composante x de l'operande), lu par les fetchs suivants qui portent
    // useRegLod. Ignore, la table de pages de Trials Fusion (mips de 2048x2048 k_1_5_5_5) etait relue au niveau des derivees : entrees vides.
    if (ngpuExt && instr.opcode == FetchOpcode::SetTextureLod)
    {
        if (instr.isPredicated)
        {
            indent();
            println("if ({}p0)", instr.predCondition ? "" : "!");
        }
        indent();
        println("texLod = {}.{};", src, SWIZZLES[instr.srcSwizzle & 0x3]);
        return;
    }

    // setGradientsH / setGradientsV : derivees lues par les fetchs suivants qui portent useRegGradients.
    if (ngpuExt && (instr.opcode == FetchOpcode::SetTextureGradientsHorz || instr.opcode == FetchOpcode::SetTextureGradientsVert))
    {
        if (instr.isPredicated)
        {
            indent();
            println("if ({}p0)", instr.predCondition ? "" : "!");
        }
        indent();
        println("{} = {}.{}{}{};", instr.opcode == FetchOpcode::SetTextureGradientsHorz ? "xeGradH" : "xeGradV", src,
            SWIZZLES[instr.srcSwizzle & 0x3], SWIZZLES[(instr.srcSwizzle >> 2) & 0x3], SWIZZLES[(instr.srcSwizzle >> 4) & 0x3]);
        return;
    }

    // getGradients : derivees ecran de la source, (ddx u, ddy u, ddx v, ddy v) comme le traducteur de reference ; aucune texture lue.
    // Supprimee, la destination gardait son ancienne valeur (Kinect Adventures! : 37 pixel shaders).
    if (ngpuExt && isPixelShader && instr.opcode == FetchOpcode::GetTextureGradients)
    {
        if (instr.isPredicated)
        {
            indent();
            println("if ({}p0)", instr.predCondition ? "" : "!");
            indent();
            out += "{\n";
            ++indentation;
        }
        const char u = SWIZZLES[instr.srcSwizzle & 0x3], v = SWIZZLES[(instr.srcSwizzle >> 2) & 0x3];
        indent();
        print("{}.", dst);
        printDstSwizzle(instr.dstSwizzle, false);
        print(" = float4(ddx_coarse({0}.{1}), ddy_coarse({0}.{1}), ddx_coarse({0}.{2}), ddy_coarse({0}.{2})).", src, u, v);
        printDstSwizzle(instr.dstSwizzle, true);
        out += ";\n";
        printDstSwizzle01(dst, instr.dstSwizzle);
        if (instr.isPredicated)
        {
            --indentation;
            indent();
            out += "}\n";
        }
        return;
    }

    const bool computedLod = ngpuExt && isPixelShader && instr.opcode == FetchOpcode::GetTextureComputedLod;
    // getBCF : un cube n'a pas de bord.
    const bool borderFraction = ngpuExt && instr.opcode == FetchOpcode::GetTextureBorderColorFrac;
    if (instr.opcode != FetchOpcode::TextureFetch && instr.opcode != FetchOpcode::GetTextureWeights && !computedLod && !borderFraction)
        return;

    if (borderFraction && instr.dimension == TextureDimension::TextureCube)
    {
        if (instr.isPredicated)
        {
            indent();
            println("if ({}p0)", instr.predCondition ? "" : "!");
            indent();
            out += "{\n";
            ++indentation;
        }
        indent();
        print("{}.", dst);
        printDstSwizzle(instr.dstSwizzle, false);
        out += " = float4(0.0, 0.0, 0.0, 0.0).";
        printDstSwizzle(instr.dstSwizzle, true);
        out += ";\n";
        printDstSwizzle01(dst, instr.dstSwizzle);
        if (instr.isPredicated)
        {
            --indentation;
            indent();
            out += "}\n";
        }
        return;
    }

    if (instr.isPredicated)
    {
        indent();
        println("if ({}p0)", instr.predCondition ? "" : "!");

        indent();
        out += "{\n";
        ++indentation;
    }

    auto printSrcRegister = [&](size_t componentCount)
        {
            print("{}.", src);

            for (size_t i = 0; i < componentCount; i++)
                out += SWIZZLES[((instr.srcSwizzle >> (i * 2))) & 0x3];
        };

    std::string constName;
    const char* constNamePtr = nullptr;
#ifdef UNLEASHED_RECOMP
    bool subtractFromOne = false;
#endif

    // Le champ const d'une fetch fait 5 bits (0-31) mais le matériel n'expose que 16 échantillonneurs
    // par étape (l'API D3D de la console ne permet SetTexture que sur 0-15) ; les VS du Dashboard 13604
    // encodent 16-31 dans ce champ (indicateurs ou second banc). L'indice matériel est constIndex & 15 ;
    // sans masque, les fetches concernées
    // émettaient s19_* sans déclaration (2 VS du boot 13604, mesuré le 2026-11-21).
    const uint32_t samplerIndex = instr.constIndex & 15;
    auto findResult = samplers.find(samplerIndex);
    if (findResult != samplers.end())
    {
        constNamePtr = findResult->second;

    #ifdef UNLEASHED_RECOMP
        subtractFromOne = hasMtxPrevInvViewProjection && strcmp(constNamePtr, "sampZBuffer") == 0;
    #endif
    }
    else
    {
        // Vertex shader sans table : 16-19 = echantillonneurs de VS (table a part, comme ceux que nomme la table de constantes).
        constName = fmt::format("{}{}", !isPixelShader && instr.constIndex >= 16 && instr.constIndex < 20 ? "sv" : "s", samplerIndex);
        constNamePtr = constName.c_str();
    }

#ifdef UNLEASHED_RECOMP
    if (instr.constIndex == 0 && instr.dimension == TextureDimension::Texture2D)
    {
        indent();
        print("pixelCoord = getPixelCoord({}_Texture2DDescriptorIndex, ", constNamePtr);
        printSrcRegister(2);
        out += ");\n";
    }
#endif

    indent();
    print("{}.", dst);
    printDstSwizzle(instr.dstSwizzle, false);

    out += " = ";
    switch (instr.opcode)
    {
    case FetchOpcode::TextureFetch:
    {
    #ifdef UNLEASHED_RECOMP
        if (subtractFromOne)
            out += "1.0 - ";
    #endif

        out += "tfetch";
        break;
    }
    case FetchOpcode::GetTextureWeights:
    {
        out += "getWeights";
        break;
    }
    case FetchOpcode::GetTextureComputedLod:
    {
        out += "getLod";
        break;
    }
    case FetchOpcode::GetTextureBorderColorFrac:
    {
        out += "getBCF";
        break;
    }
    }

    std::string_view dimension;
    uint32_t componentCount = 0;

    switch (instr.dimension)
    {
    case TextureDimension::Texture1D:
        // Les descripteurs partagés ne couvrent que 2D/3D/Cube (TEXTURE_DIMENSIONS, ABI hôte) :
        // une texture 1D du xenos est échantillonnée comme une 2D de hauteur 1 (VS du Dashboard
        // 13604 « inResiduals », mesuré le 2026-11-21) ; tfetch1D lit aussi une 1D plus large
        // qu'une image hôte, repliée par le rendu natif en plusieurs rangées (dashnui).
        dimension = "2D";
        componentCount = 2;
        if (instr.opcode == FetchOpcode::TextureFetch || borderFraction)
            out += "1D";
        break;
    case TextureDimension::Texture2D:
        dimension = "2D";
        componentCount = 2;
        break;
    case TextureDimension::Texture3D:
        dimension = "3D";
        componentCount = 3;
        break;
    case TextureDimension::TextureCube:
        dimension = "Cube";
        componentCount = 3;
        break;
    }

    if (instr.dimension != TextureDimension::Texture1D || (instr.opcode != FetchOpcode::TextureFetch && !borderFraction))
        out += dimension;

    // Coordonnees en texels (UnnormalizedTextureCoords) : rendu natif ngpu (dashnui : indices de texel) ; un cube se lit en (s, t, face).
    const bool textureFetch = instr.opcode == FetchOpcode::TextureFetch;
    const bool cube = instr.dimension == TextureDimension::TextureCube;
    const bool denormalized = instr.texCoordDenorm && ngpuExt && !cube;
    // Niveau lu, comme le traducteur de reference : niveau des derivees seulement si le fetch le demande (useCompLod) : celles de l'ecran (pixel
    // shader) ou celles du shader (useRegGradients, les deux etapes) ; plus `texLod` de setTexLOD (useRegLod), plus le biais de l'instruction
    // (lodBias, 1/16 de niveau ; celui de la fetch constant est applique par l'echantillonneur hote). Ignores : reflets et lueurs lus au mauvais
    // mip, texel flou la ou le niveau 0 est demande.
    const bool nativeFetch = ngpuExt && textureFetch;
    const bool gradientLod = nativeFetch && instr.useCompLod && instr.useRegGradients;
    const bool derivativeLod = isPixelShader && instr.useCompLod && !instr.useRegGradients;
    const bool explicitLod = nativeFetch && !gradientLod && !derivativeLod && instr.useRegLod;
    const bool fixedLod = nativeFetch && !gradientLod && !derivativeLod && !instr.useRegLod && (isPixelShader || instr.lodBias != 0);
    const bool biasedLod = nativeFetch && derivativeLod && (instr.useRegLod || instr.lodBias != 0);
    // Filtre point impose par l'instruction (mag et min a 0 ; 3 = celui de la fetch constant) : l'echantillonneur hote suit la fetch
    // constant, la coordonnee est donc ramenee au centre du texel (cartes d'ombres et profondeurs, sinon melangees).
    const bool pointFetch = nativeFetch && instr.dimension == TextureDimension::Texture2D && !gradientLod && !explicitLod && !biasedLod &&
        instr.lodBias == 0 && instr.magFilter == 0 && instr.minFilter == 0;
    if (gradientLod)
        out += "Grad";
    else if (explicitLod)   // en 2D, un niveau au-dela du dernier lit zero (tfetch2DLod)
        out += instr.dimension == TextureDimension::Texture2D ? "Lod" : "Level";
    else if (biasedLod)
        out += "Bias";
    else if (pointFetch)
        out += "Point";
    else if (fixedLod)
        out += "Level";
    else if (denormalized && textureFetch)
        out += "Denorm";

#ifdef UNLEASHED_RECOMP
    if (bicubic)
        out += "Bicubic";
#endif

    print("({0}_Texture{1}DescriptorIndex, {0}_SamplerDescriptorIndex, ", constNamePtr, dimension);
    printSrcRegister(componentCount);

    const bool hasOffset = instr.offsetX || instr.offsetY || instr.offsetZ;
    const bool explicitArguments = gradientLod || explicitLod || biasedLod || fixedLod;
    if (instr.dimension == TextureDimension::Texture1D || instr.dimension == TextureDimension::Texture2D)
    {
        print(", float2({}, {})", instr.offsetX * 0.5f, instr.offsetY * 0.5f);
    }
    else if (instr.dimension == TextureDimension::Texture3D && textureFetch && (hasOffset || explicitArguments))
    {
        // Décalage en texels, couche comprise (dashnui : les 4 couches d'une 2D empilée lues à la même coordonnée).
        print(", float3({}, {}, {})", instr.offsetX * 0.5f, instr.offsetY * 0.5f, instr.offsetZ * 0.5f);
    }

    // Niveau (ou echelle des derivees) : texLod de setTexLOD et biais de l'instruction.
    std::string lod = instr.useRegLod ? "texLod" : "0.0";
    if (instr.lodBias)
        lod += fmt::format(" + ({})", float(instr.lodBias) / 16.0f);
    if (gradientLod)
        print(", xeGradH, xeGradV, exp2({})", lod);
    else if (explicitLod || biasedLod || fixedLod)
        print(", {}", lod);

    // Coordonnees en texels : dit a l'aide (les cubes n'en ont pas).
    if (instr.opcode == FetchOpcode::GetTextureWeights || borderFraction || (!cube && (explicitArguments || pointFetch)))
        print(", {}", denormalized ? "true" : "false");

    out += ").";

    printDstSwizzle(instr.dstSwizzle, true);

    out += ";\n";

    printDstSwizzle01(dst, instr.dstSwizzle);

    if (instr.isPredicated)
    {
        --indentation;
        indent();
        out += "}\n";
    }
}

// Sorties (PIXEL_SHADER_OUTPUT_*) ecrites par les instructions ALU des blocs exec, `size` en instructions de 3 mots.
static uint32_t writtenPixelOutputs(const be<uint32_t>* code, uint32_t size)
{
    uint32_t outputs = 0;
    uint32_t limit = size;
    for (uint32_t slot = 0; slot < limit * 2; ++slot)
    {
        const uint32_t w0 = code[slot / 2 * 3], w1 = code[slot / 2 * 3 + 1], w2 = code[slot / 2 * 3 + 2];
        const uint64_t cf = (slot & 1) ? (uint64_t(w2) << 16) | (w1 >> 16) : (uint64_t(w1 & 0xFFFF) << 32) | w0;
        const uint32_t opcode = (cf >> 44) & 0xF;
        if (!((opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14))
            continue;
        const uint32_t address = cf & 0xFFF, count = (cf >> 12) & 0x7, sequence = (cf >> 16) & 0xFFF;
        if (address != 0)
            limit = std::min(limit, address);
        for (uint32_t i = 0; i < count && address + i < size; ++i)
        {
            if ((sequence >> (i * 2)) & 0x1)
                continue;
            AluInstruction alu;
            uint32_t words[3] = { code[(address + i) * 3], code[(address + i) * 3 + 1], code[(address + i) * 3 + 2] };
            memcpy(&alu, words, sizeof(words));
            if (!alu.exportData || (alu.vectorWriteMask | alu.scalarWriteMask) == 0)
                continue;
            if (alu.vectorDest <= uint32_t(ExportRegister::PSColor3))
                outputs |= PIXEL_SHADER_OUTPUT_COLOR0 << alu.vectorDest;
            else if (alu.vectorDest == uint32_t(ExportRegister::PSDepth))
                outputs |= PIXEL_SHADER_OUTPUT_DEPTH;
        }
    }
    return outputs;
}

void ShaderRecompiler::recompile(const AluInstruction& instr)
{
    // Operations inexistantes : ce n'est pas un microcode (faux positif d'un balayage, memoire reprise par autre chose).
    if (uint32_t(instr.scalarOpcode) > uint32_t(AluScalarOpcode::RetainPrev) || uint32_t(instr.vectorOpcode) > uint32_t(AluVectorOpcode::MaxA))
    {
        invalid = true;
        invalidReason = fmt::format("operation inexistante (vectorielle {}, scalaire {})", uint32_t(instr.vectorOpcode), uint32_t(instr.scalarOpcode));
        return;
    }

    if (instr.isPredicated)
    {
        indent();
        println("if ({}p0)", instr.predicateCondition ? "" : "!");

        indent(); 
        out += "{\n";
        ++indentation;
    }

    enum
    {
        VECTOR_0,
        VECTOR_1,
        VECTOR_2,
        SCALAR_0,
        SCALAR_1,
        SCALAR_CONSTANT_0,
        SCALAR_CONSTANT_1
    };

    // Components the vector operation writes (a component of an export that both masks name is the constant 1, written further down).
    const uint32_t vectorLanes = instr.exportData ? instr.vectorWriteMask & ~instr.scalarWriteMask : instr.vectorWriteMask;
    bool scalarReadsVectorResult = false;

    // Predicate, address register and kill operations read fixed components whatever the write mask: .w for p0 and a0, .x for the
    // predicate counter, all four for a kill (one is enough when both swizzles repeat it).
    const auto sameLanes = [&](uint32_t a, uint32_t b)
        {
            const auto same = [&](uint32_t swizzle) { return (((swizzle >> (a * 2)) + a) & 0x3) == (((swizzle >> (b * 2)) + b) & 0x3); };
            return same(instr.src1Swizzle) && same(instr.src2Swizzle);
        };
    const uint32_t killLanes = sameLanes(0, 1) && sameLanes(0, 2) && sameLanes(0, 3) ? 0b1 : 0b1111;
    const auto pushComparison = [&]()
        {
            switch (instr.vectorOpcode)
            {
            case AluVectorOpcode::SetpEqPush: return "==";
            case AluVectorOpcode::SetpNePush: return "!=";
            case AluVectorOpcode::SetpGtPush: return ">";
            default: return ">=";
            }
        };

    // Text of an operand. `lanes`: components of the operation read from a vector operand (0: those its opcode and write mask imply).
    auto op = [&](size_t operand, uint32_t lanes = 0)
        {
            size_t reg = 0;
            size_t swizzle = 0;
            bool select = true;
            bool negate = false;
            bool abs = false;
            bool relativeTemp = false;

            switch (operand)
            {
            case SCALAR_CONSTANT_0:
                reg = instr.src3Register;
                swizzle = instr.src3Swizzle;
                select = false;
                negate = instr.src3Negate;
                abs = instr.absConstants;
                break;

            case SCALAR_CONSTANT_1:
                reg = (uint32_t(instr.scalarOpcode) & 1) | (instr.src3Select << 1) | (instr.src3Swizzle & 0x3C);
                swizzle = instr.src3Swizzle;
                select = true;
                negate = instr.src3Negate;
                abs = instr.absConstants;
                break;

            default:
                switch (operand)
                {
                case VECTOR_0:
                    reg = instr.src1Register;
                    swizzle = instr.src1Swizzle;
                    select = instr.src1Select;
                    negate = instr.src1Negate;
                    break;
                case VECTOR_1:
                    reg = instr.src2Register;
                    swizzle = instr.src2Swizzle;
                    select = instr.src2Select;
                    negate = instr.src2Negate;
                    break;
                case VECTOR_2:
                case SCALAR_0:
                case SCALAR_1:
                    reg = instr.src3Register;
                    swizzle = instr.src3Swizzle;
                    select = instr.src3Select;
                    negate = instr.src3Negate;
                    break;
                }

                if (select)
                {
                    abs = (reg & 0x80) != 0;
                    relativeTemp = (reg & 0x40) != 0;
                    reg &= 0x3F;
                }
                else
                {
                    abs = instr.absConstants;
                }

                break;
            }

            std::string regFormatted;

            if (select)
            {
                regFormatted = Gpr(reg, relativeTemp);

                // A relative register may be any of them, the vector destination included.
                if (operand >= SCALAR_0 && !instr.exportData &&
                    (reg == instr.vectorDest || relativeTemp || instr.vectorDestRelative))
                {
                    const bool first = operand == SCALAR_0 || operand == SCALAR_CONSTANT_0;
                    scalarReadsVectorResult |= ((vectorLanes >> (first ? ((swizzle >> 6) + 3) & 0x3 : swizzle & 0x3)) & 0x1) != 0;
                }
            }
            else
            {
                // Which of const_0_rel_abs / const_1_rel_abs an operand takes depends on the constants before it.
                bool relative = false;
                switch (operand)
                {
                case VECTOR_0: relative = instr.const0Relative; break;
                case VECTOR_1: relative = instr.src1Select ? instr.const0Relative : instr.const1Relative; break;
                default: relative = (instr.src1Select && instr.src2Select) ? instr.const0Relative : instr.const1Relative; break;
                }

                auto findResult = float4Constants.find(reg);
                if (findResult != float4Constants.end())
                {
                    const char* constantName = reinterpret_cast<const char*>(constantTableData + findResult->second->name);
                    if (findResult->second->registerCount > 1)
                    {
                    #ifdef UNLEASHED_RECOMP
                        if (hasMtxProjection && strcmp(constantName, "g_MtxProjection") == 0)
                        {
                            regFormatted = fmt::format("(iterationIndex == 0 ? mtxProjectionReverseZ[{0}] : mtxProjection[{0}])",
                                reg - findResult->second->registerIndex);
                        }
                        else
                    #endif
                        {
                            regFormatted = fmt::format("{}({}{})", constantName,
                                reg - findResult->second->registerIndex, relative ? (instr.constAddressRegisterRelative ? " + a0" : " + aL") : "");
                        }
                    }
                    else
                    {
                        assert(!instr.const0Relative && !instr.const1Relative);
                        regFormatted = constantName;
                    }
                }
                else
                {
                    // Literal definitions are locals; other registers no
                    // constant table entry names are read from the buffer, +a0 / +aL included (skinning bones).
                    if (relative && !float4Definitions.count(reg))
                        regFormatted = fmt::format("xr_crel({} + {})", reg, instr.constAddressRegisterRelative ? "a0" : "aL");
                    else
                        regFormatted = fmt::format(float4Definitions.count(reg) ? "c{}" : "xr_c{}", reg);
                }
            }

            std::string result;

            if (negate)
                result += '-';

            if (abs)
                result += "abs(";

            result += regFormatted;
            result += '.';

            switch (operand)
            {
            case VECTOR_0:
            case VECTOR_1:
            case VECTOR_2:
            {
                uint32_t mask;

                switch (instr.vectorOpcode)
                {
                case AluVectorOpcode::Dp2Add:
                    mask = (operand == VECTOR_2) ? 0b1 : 0b11;
                    break;

                case AluVectorOpcode::Dp3:
                    mask = 0b111;
                    break;

                case AluVectorOpcode::Dp4:
                case AluVectorOpcode::Max4:
                    mask = 0b1111;
                    break;

                default:
                    mask = vectorLanes != 0 ? vectorLanes : 0b1;
                    break;
                }

                if (lanes != 0)
                    mask = lanes;

                for (size_t i = 0; i < 4; i++)
                {
                    if ((mask >> i) & 0x1)
                        result += SWIZZLES[((swizzle >> (i * 2)) + i) & 0x3];
                }

                break;
            }

            case SCALAR_0:
            case SCALAR_CONSTANT_0:
                result += SWIZZLES[((swizzle >> 6) + 3) & 0x3];
                break;

            case SCALAR_1:
            case SCALAR_CONSTANT_1:
                result += SWIZZLES[swizzle & 0x3];
                break;
            }

            if (abs)
                result += ")";

            return result;
        };

    // Un kill dans un vertex shader (memexport de Kinect Adventures!) n'a aucun effet visible et DXC refuse le discard hors pixel shader.
    switch (isPixelShader ? instr.vectorOpcode : AluVectorOpcode(0xFFFFFFFFu))
    {
    case AluVectorOpcode::KillEq:
        indent();
        println("clip(any({} == {}) ? -1 : 1);", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
        break;
    
    case AluVectorOpcode::KillGt:
        indent();
        println("clip(any({} > {}) ? -1 : 1);", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
        break;
    
    case AluVectorOpcode::KillGe:
        indent();
        println("clip(any({} >= {}) ? -1 : 1);", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
        break;
    
    case AluVectorOpcode::KillNe:
        indent();
        println("clip(any({} != {}) ? -1 : 1);", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
        break;
    }

    bool closeIfBracket = false;

    std::string_view exportRegister;
    // Memory export: the address (eA) and up to five elements (eM0 to eM4), stored by memExport.
    const bool memoryExport = memExportExt && instr.exportData && instr.vectorDest >= uint32_t(ExportRegister::ExportAddress) &&
        instr.vectorDest <= uint32_t(ExportRegister::ExportData4);
    if (memoryExport)
    {
        static constexpr const char* MEMORY_EXPORT_REGISTERS[] = { "eA", "eM0", "eM1", "eM2", "eM3", "eM4" };
        exportRegister = MEMORY_EXPORT_REGISTERS[instr.vectorDest - uint32_t(ExportRegister::ExportAddress)];
        usesMemoryExport = true;
    }
    else if (instr.exportData)
    {
        if (isPixelShader)
        {
            switch (ExportRegister(instr.vectorDest))
            {
            case ExportRegister::PSColor0:
                exportRegister = "oC0";
                break;        
            case ExportRegister::PSColor1:
                exportRegister = "oC1";
                break;        
            case ExportRegister::PSColor2:
                exportRegister = "oC2";
                break;            
            case ExportRegister::PSColor3:
                exportRegister = "oC3";
                break;           
            case ExportRegister::PSDepth:
                exportRegister = "oDepth";
                break;
            }
        }
        else
        {
            switch (ExportRegister(instr.vectorDest))
            {
            case ExportRegister::VSPointSizeEdgeFlagKillVertex:
                exportRegister = "xeVertexExport";
                writesVertexExport = true;
                break;

            case ExportRegister::VSPosition:
                exportRegister = "oPos";

            #ifdef UNLEASHED_RECOMP
                if (hasMtxProjection)
                {
                    indent();
                    out += "if ((g_SpecConstants() & SPEC_CONSTANT_REVERSE_Z) == 0 || iterationIndex == 0)\n";
                    indent();
                    out += "{\n";
                    ++indentation;

                    closeIfBracket = true;
                }
            #endif

                break;

            default:
            {
                auto findResult = interpolators.find(instr.vectorDest);
                if (findResult == interpolators.end())
                {
                    // Export vers un interpolateur que le header ne déclare pas : le matériel
                    // l'ignorerait — on saute l'instruction au lieu de déréférencer end()
                    // (assert inopérant en Release, SIGSEGV mesuré sur les VS 13604). Le bloc
                    // prédiqué, ouvert en tête de fonction, doit être refermé.
                    std::fprintf(stderr, "XenosRecomp : export vers l'interpolateur %u non déclaré, instruction ignorée\n",
                        instr.vectorDest);
                    break;   // written to xeDiscard: the predicate, a0 and kills of the pair still apply
                }
                exportRegister = findResult->second;
                break;
            }
            }
        }
    }

    // An export without a host output goes to a scratch register: it used to overwrite the GPR of the same number.
    if (instr.exportData && exportRegister.empty())
    {
        exportRegister = "xeDiscard";
        usesDiscard = true;
    }

    if (instr.vectorOpcode >= AluVectorOpcode::SetpEqPush && instr.vectorOpcode <= AluVectorOpcode::SetpGePush)
    {
        indent();
        println("p0 = {} == 0.0 && {} {} 0.0;", op(VECTOR_0, 0b1000), op(VECTOR_1, 0b1000), pushComparison());
    }
    else if (instr.vectorOpcode >= AluVectorOpcode::MaxA)
    {
        indent();
        println("a0 = (int)clamp(floor({} + 0.5), -256.0, 255.0);", op(VECTOR_0, 0b1000));
    }

    // The statement of the vector operation: rewritten below when the scalar operation reads what it writes.
    const size_t vectorStatement = out.size();
    size_t vectorDestination = 0;
    std::string vectorRegister, vectorComponents;

    if (vectorLanes != 0)
    {
        vectorRegister = exportRegister.empty() ? Gpr(instr.vectorDest, instr.vectorDestRelative) : std::string(exportRegister);
        vectorComponents = ".";
        for (size_t i = 0; i < 4; i++)
        {
            if ((vectorLanes >> i) & 0x1)
                vectorComponents += SWIZZLES[i];
        }

        indent();
        vectorDestination = out.size();
        out += vectorRegister;
        out += vectorComponents;
        out += " = ";

        if (instr.vectorSaturate)
            out += "saturate(";

        switch (instr.vectorOpcode)
        {
        case AluVectorOpcode::Add:
            print("{} + {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Mul:
            print("{} * {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Max:
        case AluVectorOpcode::MaxA:
            print("max({}, {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Min:
            print("min({}, {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Seq:
            print("{} == {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sgt:
            print("{} > {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sge:
            print("{} >= {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sne:
            print("{} != {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Frc:
            print("frac({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Trunc:
            print("trunc({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Floor:
            print("floor({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Mad:
            print("{} * {} + {}", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndEq:
            print("select({} == 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndGe:
            print("select({} >= 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndGt:
            print("select({} > 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::Dp4:
        case AluVectorOpcode::Dp3:
            print("dot({}, {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Dp2Add:
            print("dot({}, {}) + {}", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::Cube:
            // Operands are Rs.zzxy / Rs.yxzz of the direction: lanes z, w, x of the first one give it back, whatever
            // register components the microcode swizzle takes them from.
            print("cube(({}).zwx){}", op(VECTOR_0, 0b1111), vectorLanes != 0b1111 ? vectorComponents : "");
            break;

        case AluVectorOpcode::Max4:
            print("max4({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::SetpEqPush:
        case AluVectorOpcode::SetpNePush:
        case AluVectorOpcode::SetpGtPush:
        case AluVectorOpcode::SetpGePush:
            if (sameLanes(0, 3))
                print("p0 ? 0.0 : {} + 1.0", op(VECTOR_0, 0b1));
            else
                print("({0} == 0.0 && {1} {2} 0.0) ? 0.0 : {0} + 1.0", op(VECTOR_0, 0b1), op(VECTOR_1, 0b1), pushComparison());
            break;

        case AluVectorOpcode::KillEq:
            print("any({} == {})", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
            break;

        case AluVectorOpcode::KillGt:
            print("any({} > {})", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
            break;

        case AluVectorOpcode::KillGe:
            print("any({} >= {})", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
            break;

        case AluVectorOpcode::KillNe:
            print("any({} != {})", op(VECTOR_0, killLanes), op(VECTOR_1, killLanes));
            break;

        case AluVectorOpcode::Dst:
            print("dst({}, {}){}", op(VECTOR_0, 0b1111), op(VECTOR_1, 0b1111), vectorComponents);
            break;
        }

        if (instr.vectorSaturate)
            out += ')';

        out += ";\n";
    }

    if (instr.scalarOpcode != AluScalarOpcode::RetainPrev)
    {
        if (instr.scalarOpcode >= AluScalarOpcode::SetpEq && instr.scalarOpcode <= AluScalarOpcode::SetpRstr)
        {
            indent();
            out += "p0 = ";

            switch (instr.scalarOpcode)
            {
            case AluScalarOpcode::SetpEq:
                print("{} == 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpNe:
                print("{} != 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpGt:
                print("{} > 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpGe:
                print("{} >= 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpInv:
                print("{} == 1.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpPop:
                print("{} - 1.0 <= 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpClr:
                out += "false";
                break;

            case AluScalarOpcode::SetpRstr:
                print("{} == 0.0", op(SCALAR_0));
                break;
            }

            out += ";\n";
        }

        indent();
        out += "ps = ";
        if (instr.scalarSaturate)
            out += "saturate(";

        switch (instr.scalarOpcode)
        {
        case AluScalarOpcode::Adds:
            print("{} + {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::AddsPrev:
            print("{} + ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::Muls:
            print("{} * {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::MulsPrev:
        case AluScalarOpcode::MulsPrev2:
            print("{} * ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::Maxs:
        case AluScalarOpcode::MaxAs:
        case AluScalarOpcode::MaxAsf:
            print("max({}, {})", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::Mins:
            print("min({}, {})", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::Seqs:
            print("{} == 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sgts:
            print("{} > 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sges:
            print("{} >= 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Snes:
            print("{} != 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Frcs:
            print("frac({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Truncs:
            print("trunc({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Floors:
            print("floor({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Exp:
            print("exp2({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Logc:
        case AluScalarOpcode::Log:
            print("clamp(log2({}), FLT_MIN, FLT_MAX)", op(SCALAR_0));
            break;

        case AluScalarOpcode::Rcpc:
        case AluScalarOpcode::Rcpf:
        case AluScalarOpcode::Rcp:
            print("clamp(rcp({}), FLT_MIN, FLT_MAX)", op(SCALAR_0));
            break;

        case AluScalarOpcode::Rsqc:
        case AluScalarOpcode::Rsqf:
        case AluScalarOpcode::Rsq:
            print("clamp(rsqrt({}), FLT_MIN, FLT_MAX)", op(SCALAR_0));
            break;

        case AluScalarOpcode::Subs:
            print("{} - {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::SubsPrev:
            print("{} - ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpEq:
        case AluScalarOpcode::SetpNe:
        case AluScalarOpcode::SetpGt:
        case AluScalarOpcode::SetpGe:
            out += "p0 ? 0.0 : 1.0";
            break;

        case AluScalarOpcode::SetpInv:
            // Xenos (runtime : interpreter.cpp kSetpInv) : p0 = (src == 1) et alors 0 -- la branche « sinon » devient active a la
            // profondeur 0 ; sans cela les conditions imbriquees dans un « sinon » ne passaient jamais (dashnui : drapeaux des centroides).
            if (ngpuExt)
                print("p0 ? 0.0 : ({0} == 0.0 ? 1.0 : {0})", op(SCALAR_0));
            else
                print("{0} == 0.0 ? 1.0 : {0}", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpPop:
            print("p0 ? 0.0 : ({} - 1.0)", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpClr:
            out += "FLT_MAX";
            break;

        case AluScalarOpcode::SetpRstr:
            print("p0 ? 0.0 : {}", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsEq:
            print("{} == 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsGt:
            print("{} > 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsGe:
            print("{} >= 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsNe:
            print("{} != 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsOne:
            print("{} == 1.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sqrt:
            print("sqrt({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Mulsc0:
        case AluScalarOpcode::Mulsc1:
            print("{} * {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Addsc0:
        case AluScalarOpcode::Addsc1:
            print("{} + {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Subsc0:
        case AluScalarOpcode::Subsc1:
            print("{} - {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Sin:
            print("sin({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Cos:
            print("cos({})", op(SCALAR_0));
            break;
        }

        if (instr.scalarSaturate)
            out += ')';

        out += ";\n";

        switch (instr.scalarOpcode)
        {
        case AluScalarOpcode::MaxAs:
            indent();
            println("a0 = (int)clamp(floor({} + 0.5), -256.0, 255.0);", op(SCALAR_0));
            break;     
        case AluScalarOpcode::MaxAsf:
            indent();
            println("a0 = (int)clamp(floor({}), -256.0, 255.0);", op(SCALAR_0));
            break;
        }
    }

    if (scalarReadsVectorResult)
    {
        // A co-issued pair reads its sources before either operation writes: the vector result waits in a temporary until the
        // scalar operation has read the register (wrong colors otherwise: 30 instructions in 14 shaders of the Dashboard).
        const std::string tabs(indentation, '\t');
        out.replace(vectorDestination, vectorRegister.size(), "xeV");
        out.insert(vectorStatement, tabs + "{\n" + tabs + "float4 xeV;\n");
        indent();
        println("{0}{1} = xeV{1};", vectorRegister, vectorComponents);
        indent();
        out += "}\n";
    }

    uint32_t scalarWriteMask = instr.scalarWriteMask;
    if (instr.exportData)
        scalarWriteMask &= ~instr.vectorWriteMask;

    if (scalarWriteMask != 0)
    {
        indent();
        if (!exportRegister.empty())
        {
            out += exportRegister;
            out += '.';
        }
        else
        {
            print("{}.", Gpr(instr.scalarDest, instr.scalarDestRelative));
        }

        for (size_t i = 0; i < 4; i++)
        {
            if ((scalarWriteMask >> i) & 0x1)
                out += SWIZZLES[i];
        }

        out += " = ps;\n";
    }

    // Un registre d'export non gere (export memoire sans XENOS_RECOMP_NGPU) n'a pas de nom : rien a ecrire (dashnui : 980AE518_PS).
    if (instr.exportData && !exportRegister.empty())
    {
        uint32_t zeroMask = instr.scalarDestRelative ? (0b1111 & ~(instr.vectorWriteMask | instr.scalarWriteMask)) : 0;
        uint32_t oneMask = instr.vectorWriteMask & instr.scalarWriteMask;

        for (size_t i = 0; i < 4; i++)
        {
            uint32_t mask = 1 << i;
            if (zeroMask & mask)
            {
                indent();
                println("{}.{} = 0.0;", exportRegister, SWIZZLES[i]);
            }
            else if (oneMask & mask)
            {
                indent();
                println("{}.{} = 1.0;", exportRegister, SWIZZLES[i]);
            }
        }
    }

    if (memoryExport && instr.vectorDest != uint32_t(ExportRegister::ExportAddress) && (instr.vectorWriteMask | instr.scalarWriteMask) != 0)
    {
        indent();
        println("eMw |= {}u;", 1u << (instr.vectorDest - uint32_t(ExportRegister::ExportData0)));
    }

    if (isPixelShader && instr.scalarOpcode >= AluScalarOpcode::KillsEq && instr.scalarOpcode <= AluScalarOpcode::KillsOne)
    {
        indent();
        out += "clip(ps != 0.0 ? -1 : 1);\n";
    }

    if (closeIfBracket)
    {
        --indentation;
        indent();
        out += "}\n";
    }

    if (instr.isPredicated)
    {
        --indentation;
        indent();
        out += "}\n";
    }
}

void ShaderRecompiler::recompile(const uint8_t* shaderData, const std::string_view& include)
{
    const auto shaderContainer = reinterpret_cast<const ShaderContainer*>(shaderData);

    // En-tête incohérent (blob pris pour un conteneur par le scanner de shaders : mots aléatoires au lieu d'un en-tête Shader) :
    // on écarte le shader (invalid) au lieu de lire hors du fichier. Les tailles sont celles du conteneur lui-même.
    {
        const uint64_t virtualSize = shaderContainer->virtualSize;
        const uint64_t physicalSize = shaderContainer->physicalSize;
        const uint64_t shaderOffset = shaderContainer->shaderOffset;
        bool valid = (shaderContainer->flags & 0xFFFFFF00) == 0x102A1100 && virtualSize >= sizeof(ShaderContainer) &&
            shaderOffset + ((shaderContainer->flags & 0x1) ? offsetof(VertexShader, vertexElementsAndInterpolators) : offsetof(PixelShader, interpolators)) <= virtualSize;

        if (valid)
        {
            auto header = reinterpret_cast<const Shader*>(shaderData + shaderOffset);
            const uint64_t interpolatorCount = (uint64_t(header->interpolatorInfo) >> 5) & 0x1F;
            const uint64_t arrayStart = shaderOffset + ((shaderContainer->flags & 0x1) ? offsetof(VertexShader, vertexElementsAndInterpolators) : offsetof(PixelShader, interpolators));
            const uint64_t wordsAvailable = virtualSize > arrayStart ? (virtualSize - arrayStart) / 4 : 0;

            valid = uint64_t(header->physicalOffset) + header->size <= physicalSize;

            if (valid && (shaderContainer->flags & 0x1))
            {
                auto vertexShader = reinterpret_cast<const VertexShader*>(header);
                valid = uint64_t(vertexShader->field18) + vertexShader->vertexElementCount + interpolatorCount <= wordsAvailable;
            }
            else if (valid)
            {
                valid = interpolatorCount <= wordsAvailable;
            }
        }

        // Table de constantes : descriptions et noms dans le conteneur (un seul blob malforme faisait tomber toute la generation).
        if (valid && shaderContainer->constantTableOffset != 0)
        {
            const uint64_t totalSize = virtualSize + physicalSize;
            const uint64_t tableOffset = shaderContainer->constantTableOffset;
            const uint64_t base = tableOffset + offsetof(ConstantTableContainer, constantTable);

            valid = base + sizeof(ConstantTable) <= totalSize;
            if (valid)
            {
                const auto& table = reinterpret_cast<const ConstantTableContainer*>(shaderData + tableOffset)->constantTable;
                const uint64_t constants = table.constants, constantInfo = base + table.constantInfo;

                valid = constantInfo + constants * sizeof(ConstantInfo) <= totalSize;
                for (uint64_t i = 0; valid && i < constants; i++)
                {
                    const uint64_t name = base + reinterpret_cast<const ConstantInfo*>(shaderData + constantInfo + i * sizeof(ConstantInfo))->name;
                    valid = name < totalSize && memchr(shaderData + name, 0, totalSize - name) != nullptr;
                }
            }
        }

        if (!valid)
        {
            invalid = true;
            return;
        }
    }

    assert((shaderContainer->flags & 0xFFFFFF00) == 0x102A1100);

    // Rendu natif ngpu_core (Dashboards ; passe de classification de dashnui.xex) : export memoire et sommets en coordonnees
    // de fenetre (PA_CL_VTE_CNTL), constantes partagees apres sa table de boucles PS (shader_common.h).
    ngpuExt = getenv("XENOS_RECOMP_NGPU") != nullptr;
    memExportExt = ngpuExt;
    if (ngpuExt)
        out += "#define XENOS_NGPU_EXT\n";

    // shader_common.h adapte ses helpers d'échantillonnage au stade : le LOD implicite (Sample)
    // n'est légal qu'en fragment/compute, un VS doit passer par SampleLevel. À définir AVANT le
    // collage du header commun. Polarity du conteneur : bit 0 = vertex shader.
    if (shaderContainer->flags & 0x1)
        out += "#define XENOS_VERTEX_SHADER 1\n\n";

    out += include;
    out += '\n';

    isPixelShader = (shaderContainer->flags & 0x1) == 0;

    // Dash 360 : les shaders sans constante n'ont pas de table (constantTableOffset == 0) -> table vide
    static const uint8_t s_emptyConstantTable[sizeof(ConstantTableContainer)] = {};
    const auto constantTableContainer = reinterpret_cast<const ConstantTableContainer*>(
        shaderContainer->constantTableOffset != 0 ? shaderData + shaderContainer->constantTableOffset : s_emptyConstantTable);
    constantTableData = reinterpret_cast<const uint8_t*>(&constantTableContainer->constantTable);

    out += "#ifdef __spirv__\n\n";

#ifdef UNLEASHED_RECOMP
    bool isMetaInstancer = false;
    bool hasIndexCount = false;
#endif

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

    #ifdef UNLEASHED_RECOMP
        if (!isPixelShader)
        {
            if (strcmp(constantName, "g_MtxProjection") == 0)
                hasMtxProjection = true;
            else if (strcmp(constantName, "g_InstanceTypes") == 0)
                isMetaInstancer = true;
            else if (strcmp(constantName, "g_IndexCount") == 0)
                hasIndexCount = true;
        }
        else
        {
            if (strcmp(constantName, "g_MtxPrevInvViewProjection") == 0)
                hasMtxPrevInvViewProjection = true;
        }
    #endif

        switch (constantInfo->registerSet)
        {
        case RegisterSet::Float4:
        {
            const char* shaderName = isPixelShader ? "Pixel" : "Vertex";

            if (constantInfo->registerCount > 1)
            {
                uint32_t tailCount = (isPixelShader ? 224 : 256) - constantInfo->registerIndex;

                println("#define {}(INDEX) select((INDEX) < {}, vk::RawBufferLoad<float4>(g_PushConstants.{}ShaderConstants + ({} + min(INDEX, {})) * 16, 0x10), 0.0)",
                    constantName, tailCount, shaderName, constantInfo->registerIndex.get(), tailCount - 1);
            }
            else
            {
                println("#define {} vk::RawBufferLoad<float4>(g_PushConstants.{}ShaderConstants + {}, 0x10)",
                    constantName, shaderName, constantInfo->registerIndex * 16);
            }
            
            for (uint16_t j = 0; j < constantInfo->registerCount; j++)
                float4Constants.emplace(constantInfo->registerIndex + j, constantInfo);

            break;
        }

        case RegisterSet::Sampler:
        {
            // Rendu natif ngpu : echantillonneurs de VS (registres 0-3) dans leur propre table (SharedConstants + 3104 : 2D, 3D, cube,
            // echantillonneur, 4 entrees chacun) ; le materiel les lit aux fetch constantes 16-19 (D3D les y place), le rendu la remplit
            // toujours. Meme sans XENOS_RECOMP_NGPU : les jeux generiques lisaient la texture du pixel shader (avatars KA blancs).
            const bool vsTable = !isPixelShader && constantInfo->registerIndex < 4;
            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            {
                println("#define {}_Texture{}DescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {})",
                    constantName, TEXTURE_DIMENSIONS[j], vsTable ? 3104 + j * 16 + constantInfo->registerIndex * 4 : j * 64 + constantInfo->registerIndex * 4);
            }

            println("#define {}_SamplerDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {})",
                constantName, vsTable ? 3104 + std::size(TEXTURE_DIMENSIONS) * 16 + constantInfo->registerIndex * 4
                                      : std::size(TEXTURE_DIMENSIONS) * 64 + constantInfo->registerIndex * 4);

            samplers.emplace(constantInfo->registerIndex, constantName);
            break;
        }

        }
    }

    // Registers the code reads that no constant table entry covers (EA's
    // shaders use raw registers next to named constants): plain loads.
    const uint32_t float4RegisterCount = 256;
    for (uint32_t i = 0; i < float4RegisterCount; i++)
    {
        if (float4Constants.count(i) == 0)
            println("#define xr_c{} vk::RawBufferLoad<float4>(g_PushConstants.{}ShaderConstants + {}, 0x10)",
                i, isPixelShader ? "Pixel" : "Vertex", i * 16);
    }

    // A register no constant table entry covers, addressed by a0 / aL.
    println("#define xr_crel(i) vk::RawBufferLoad<float4>(g_PushConstants.{}ShaderConstants + uint(clamp(i, 0, 255)) * 16, 0x10)",
        isPixelShader ? "Pixel" : "Vertex");

    // Dash 360 : échantillonneurs sans entrée dans la table de constantes -> indices lus dans les constantes partagées
    {
        for (uint32_t r = 0; r < 16; r++)
        {
            if (samplers.find(r) != samplers.end())
                continue;
            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
                println("#define s{}_Texture{}DescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {})", r, TEXTURE_DIMENSIONS[j], j * 64 + r * 4);
            println("#define s{}_SamplerDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {})", r, std::size(TEXTURE_DIMENSIONS) * 64 + r * 4);
        }
        for (uint32_t r = 0; r < 4 && !isPixelShader; r++)
        {
            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
                println("#define sv{}_Texture{}DescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {})", r, TEXTURE_DIMENSIONS[j], 3104 + j * 16 + r * 4);
            println("#define sv{}_SamplerDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {})", r, 3104 + std::size(TEXTURE_DIMENSIONS) * 16 + r * 4);
        }
    }

    out += "\n#else\n\n";

    out += "#define xr_crel(i) float4(0.0, 0.0, 0.0, 0.0)\n";

    println("cbuffer {}ShaderConstants : register(b{}, space4)", isPixelShader ? "Pixel" : "Vertex", isPixelShader ? 1 : 0);
    out += "{\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Float4)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

            print("\tfloat4 {}", constantName);

            if (constantInfo->registerCount > 1)
                print("[{}]", constantInfo->registerCount.get());

            println(" : packoffset(c{});", constantInfo->registerIndex.get());

            if (constantInfo->registerCount > 1)
            {
                uint32_t tailCount = (isPixelShader ? 224 : 256) - constantInfo->registerIndex;
                println("#define {0}(INDEX) select((INDEX) < {1}, {0}[min(INDEX, {2})], 0.0)", constantName, tailCount, tailCount - 1);
            }
        }
    }

    for (uint32_t i = 0; i < float4RegisterCount; i++)
    {
        if (float4Constants.count(i) == 0)
            println("\tfloat4 xr_c{0} : packoffset(c{0});", i);
    }

    out += "};\n\n";

    out += "cbuffer SharedConstants : register(b2, space4)\n";
    out += "{\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Sampler)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            {
                println("\tuint {}_Texture{}DescriptorIndex : packoffset(c{}.{});",
                    constantName, TEXTURE_DIMENSIONS[j], j * 4 + constantInfo->registerIndex / 4, SWIZZLES[constantInfo->registerIndex % 4]);
            }

            println("\tuint {}_SamplerDescriptorIndex : packoffset(c{}.{});",
                constantName, 4 * std::size(TEXTURE_DIMENSIONS) + constantInfo->registerIndex / 4, SWIZZLES[constantInfo->registerIndex % 4]);
        }
    }

    out += "\tDEFINE_SHARED_CONSTANTS();\n";
    out += "};\n\n";

    out += "#endif\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Bool)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);
            println("\t#define {} (1 << {})", constantName, constantInfo->registerIndex + (isPixelShader ? 16 : 0));
            boolConstants.emplace(constantInfo->registerIndex, constantName);
        }
    }

    out += '\n';

    const auto shader = reinterpret_cast<const Shader*>(shaderData + shaderContainer->shaderOffset);

    out += "#ifndef __spirv__\n";

    if (isPixelShader)
        out += "[shader(\"pixel\")]\n";
    else
        out += "[shader(\"vertex\")]\n";

    out += "#endif\n";

    out += "void main(\n";

    if (isPixelShader)
    {
        out += "\tin float4 iPos : SV_Position,\n";

        for (auto& [usage, usageIndex] : INTERPOLATORS)
            println("\tin float4 i{0}{1} : {2}{1},", USAGE_VARIABLES[uint32_t(usage)], usageIndex, USAGE_SEMANTICS[uint32_t(usage)]);

        out += "#ifdef __spirv__\n";
        out += "\tin bool iFace : SV_IsFrontFace\n";
        out += "#else\n";
        out += "\tin uint iFace : SV_IsFrontFace\n";
        out += "#endif\n";

        // L'en-tete peut declarer moins de sorties que le microcode n'en ecrit (Crackdown, vfx_shaders.spk : oC1 a oC3).
        pixelOutputs = uint32_t(reinterpret_cast<const PixelShader*>(shader)->outputs) |
            writtenPixelOutputs(reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + shader->physicalOffset), shader->size / 12);
        for (uint32_t target = 0; target < 4; ++target)
        {
            if (pixelOutputs & (PIXEL_SHADER_OUTPUT_COLOR0 << target))
                print(",\n\tout float4 oC{0} : SV_Target{0}", target);
        }
        if (pixelOutputs & PIXEL_SHADER_OUTPUT_DEPTH)
            out += ",\n\tout float oDepth : SV_Depth";
    }
    else
    {
        auto vertexShader = reinterpret_cast<const VertexShader*>(shader);
        // Le header des VS du Dashboard 13604 répète les éléments identiques pour chaque fetch constante
        // (TexCoord6/7/8 quatre fois, mesuré le 2026-11-21) : la signature d'entrée ne doit déclarer
        // chaque (usage, index) qu'une fois, dxc refusant le paramètre redéfini. Les définitions de
        // fetch (vertexElements, par adresse) restent toutes en place.
        std::set<std::pair<uint32_t, uint32_t>> declaredInputs;
        const std::vector<bool> computedIndices = ngpu_core::ComputedVertexIndices(
            shaderData + shaderContainer->virtualSize + shader->physicalOffset, shader->size);
        vertexIndexInput = ngpuExt || std::find(computedIndices.begin(), computedIndices.end(), true) != computedIndices.end();
        for (uint32_t i = 0; i < vertexShader->vertexElementCount; i++)
        {
            union
            {
                VertexElement vertexElement;
                uint32_t value;
            };

            value = vertexShader->vertexElementsAndInterpolators[vertexShader->field18 + i];

            vertexElements.emplace(uint32_t(vertexElement.address), vertexElement);

            // vfetch dont l'indice n'est pas celui du sommet (autre registre, autre composante de r0, r0.x réécrit) :
            // lecture indexée (xeIndexedVertexFetch), pas d'entrée de sommet dans la signature.
            if (vertexElement.address < computedIndices.size() && computedIndices[vertexElement.address])
            {
                indexedElements.emplace(uint32_t(vertexElement.address), i);
                continue;
            }

            if (!declaredInputs.emplace(uint32_t(vertexElement.usage), uint32_t(vertexElement.usageIndex)).second)
                continue;  // entrée déjà déclarée dans la signature

            const char* usageType = USAGE_TYPES[uint32_t(vertexElement.usage)];

        #ifdef UNLEASHED_RECOMP
            if ((vertexElement.usage == DeclUsage::TexCoord && vertexElement.usageIndex == 2 && isMetaInstancer) ||
                (vertexElement.usage == DeclUsage::Position && vertexElement.usageIndex == 1))
            {
                usageType = "uint4";
            }
        #endif

            out += '\t';

            bool hasLocation = false;
            for (auto& usageLocation : USAGE_LOCATIONS)
            {
                if (usageLocation.usage == vertexElement.usage && usageLocation.usageIndex == vertexElement.usageIndex)
                {
                    print("[[vk::location({})]] ", usageLocation.location);
                    hasLocation = true;
                    break;
                }
            }
            if (!hasLocation)  // dxc refuse la signature : ajouter la paire à USAGE_LOCATIONS et à ngpu_core/src/renderer.cpp
                fprintf(stderr, "avertissement : entree de sommet sans location : usage %u index %u\n",
                    uint32_t(vertexElement.usage), uint32_t(vertexElement.usageIndex));

            println("in {0} i{1}{2} : {3}{2},", usageType, USAGE_VARIABLES[uint32_t(vertexElement.usage)],
                uint32_t(vertexElement.usageIndex), USAGE_SEMANTICS[uint32_t(vertexElement.usage)]);
        }

        if (vertexIndexInput)
            out += "\tin uint iVertexId : SV_VertexID,\n";
    #ifdef UNLEASHED_RECOMP
        if (hasIndexCount)
        {
            out += "\tin uint iInstanceId : SV_InstanceID,\n";
        }
    #endif

        out += "\tout float4 oPos : SV_Position";
        // Plans de coupe utilisateur (SPIR-V seul, xeClipDistances de shader_common.h).
        out += "\n#ifdef __spirv__\n\t,out float4 oClip0 : SV_ClipDistance0,\n\tout float2 oClip1 : SV_ClipDistance1\n"
               "//@CULL_OUTPUT\n#endif\n";

        for (auto& [usage, usageIndex] : INTERPOLATORS)
            print(",\n\tout float4 o{0}{1} : {2}{1}", USAGE_VARIABLES[uint32_t(usage)], usageIndex, USAGE_SEMANTICS[uint32_t(usage)]);
    }

    out += ")\n";
    out += "{\n";

#ifdef UNLEASHED_RECOMP
    if (hasMtxProjection)
    {
        specConstantsMask |= SPEC_CONSTANT_REVERSE_Z;

        out += "\toPos = 0.0;\n";

        out += "\tfloat4x4 mtxProjection = float4x4(g_MtxProjection(0), g_MtxProjection(1), g_MtxProjection(2), g_MtxProjection(3));\n";
        out += "\tfloat4x4 mtxProjectionReverseZ = mul(mtxProjection, float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 1, 1));\n";

        out += "\t[unroll] for (int iterationIndex = 0; iterationIndex < 2; iterationIndex++)\n";
        out += "\t{\n";
    }
#endif

    std::set<int> int4Definitions;

    if (shaderContainer->definitionTableOffset != NULL)
    {
        // Les blobs que le scanner de shaders extrait des archives d'un jeu ne sont pas tous valides (en-tête plausible, table de
        // définitions illisible : Kinect Adventures!, 4 shaders sur 818) ; sans contrôle des bornes la lecture sortait du fichier (SIGSEGV).
        const uint32_t virtualEnd = shaderContainer->virtualSize;
        const uint64_t totalSize = uint64_t(shaderContainer->virtualSize) + shaderContainer->physicalSize;
        bool valid = uint64_t(shaderContainer->definitionTableOffset) + offsetof(DefinitionTable, definitions) + 8 <= virtualEnd;

        if (valid)
        {
            auto table = reinterpret_cast<const DefinitionTable*>(shaderData + shaderContainer->definitionTableOffset);
            const be<uint32_t>* p = table->definitions;
            const be<uint32_t>* end = reinterpret_cast<const be<uint32_t>*>(shaderData + virtualEnd);

            while (valid && p < end && *p != 0)
            {
                if (p + 2 > end)
                {
                    valid = false;
                    break;
                }

                auto definition = reinterpret_cast<const Float4Definition*>(p);
                uint64_t extent = uint64_t(shaderContainer->virtualSize) + definition->physicalOffset + ((uint32_t(definition->count) + 3) / 4) * 16ull;
                if (extent > totalSize)
                    valid = false;

                p += 2;
            }

            if (valid && p >= end)
                valid = false;

            if (valid)
            {
                ++p;
                while (valid && p < end && *p != 0)
                {
                    auto definition = reinterpret_cast<const Int4Definition*>(p);
                    if (p + 2 + definition->count > end)
                        valid = false;
                    else
                        p += 2 + definition->count;
                }
            }
        }

        if (!valid)
        {
            invalid = true;
            return;
        }
    }

    if (shaderContainer->definitionTableOffset != NULL)
    {
        auto definitionTable = reinterpret_cast<const DefinitionTable*>(shaderData + shaderContainer->definitionTableOffset);
        auto definitions = definitionTable->definitions;
        while (*definitions != 0)
        {
            auto definition = reinterpret_cast<const Float4Definition*>(definitions);
            auto value = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + definition->physicalOffset);
            for (uint16_t i = 0; i < (definition->count + 3) / 4; i++)
            {
                float4Definitions.insert(definition->registerIndex + i - (isPixelShader ? 256 : 0));
                println("\tfloat4 c{} = asfloat(uint4(0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}));",
                    definition->registerIndex + i - (isPixelShader ? 256 : 0), value[0].get(), value[1].get(), value[2].get(), value[3].get());

                value += 4;
            }
            definitions += 2;
        }
        ++definitions;
        while (*definitions != 0)
        {
            auto definition = reinterpret_cast<const Int4Definition*>(definitions);
            for (uint16_t i = 0; i < definition->count; i++)
            {
                union
                {
                    uint32_t value;
                    struct
                    {
                        uint8_t x;   // count
                        uint8_t y;   // start
                        int8_t z;    // step
                        int8_t w;
                    };
                };

                value = definition->values[i].get();

                int4Definitions.insert((definition->registerIndex - 8992) / 4 + i);
                println("\tint4 i{} = int4({}, {}, {}, {});",
                    (definition->registerIndex - 8992) / 4 + i, x, y, z, w);
            }
            definitions += 2;
            definitions += definition->count;
        }

        out += "\n";
    }

    bool printedRegisters[64]{};  // 64 GPR : les pixel shaders de dashnui (conteneur 0x102A1110) en emploient jusqu'a r40

    // Loop constants the shader does not define itself (vertex i0..i15, pixel i16..i31; the loop count is the low byte), set by the game
    // and kept per draw in SharedConstants: pixelLoops (+1312), vertexLoops (+3168).
    {
        const int first = isPixelShader ? 16 : 0;
        const int table = isPixelShader ? 1312 : 3168;
        out += "#ifdef __spirv__\n";
        for (int n = first; n < first + 16; n++)
        {
            if (!int4Definitions.count(n))
            {
                // Count (bits 0-7), start of aL (8-15), signed step (16-23).
                println("\tuint xeLoopBits{} = vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {});", n, table + (n - first) * 4);
                println("\tint4 i{0} = int4(xeLoopBits{0} & 0xFF, (xeLoopBits{0} >> 8) & 0xFF, asint(xeLoopBits{0} << 8) >> 24, 0);", n);
            }
        }
        out += "#endif\n";
    }

    uint32_t interpolatorCount = (shader->interpolatorInfo >> 5) & 0x1F;

    // Cle = microcode : plusieurs conteneurs ont le meme microcode et des semantiques differentes (Crackdown, PS BBC18FB5FF744C5B : TEXCOORD0 ou
    // TEXCOORD1 dans r0), une seule traduction est gardee. Lien par numero de registre, comme le GPU ; l'hote suit les semantiques
    // d'un couple dont les registres different (ngpu_core/src/interpolator_link.h).
    const bool linkByRegister = getenv("XENOS_RECOMP_MICROCODE_KEY") != nullptr;

    for (uint32_t i = 0; i < interpolatorCount; i++)
    {
        union
        {
            Interpolator interpolator;
            uint32_t value;
        };
    
        if (isPixelShader)
        {
            value = reinterpret_cast<const PixelShader*>(shader)->interpolators[i];
            DeclUsage usage = interpolator.usage;
            uint32_t usageIndex = interpolator.usageIndex;
            if (linkByRegister)
            {
                usage = DeclUsage::TexCoord;
                usageIndex = interpolator.reg;
            }
            CanonicalInterpolator(usage, usageIndex);
            println("\tfloat4 r{} = i{}{};", uint32_t(interpolator.reg), USAGE_VARIABLES[uint32_t(usage)], usageIndex);
            printedRegisters[interpolator.reg] = true;
        }
        else
        {
            auto vertexShader = reinterpret_cast<const VertexShader*>(shader);
            value = vertexShader->vertexElementsAndInterpolators[vertexShader->field18 + vertexShader->vertexElementCount + i];
            // Clé = numéro de registre d'export (interpolator.reg), pas la position dans la liste :
            // le header des VS du Dashboard 13604 compactionne ses listes (trous d'interpolateurs
            // non utilisés), et les exports référencent le registre réel — indexer par position
            // faisait rater la recherche et planter le recompilateur (SIGSEGV, 64 VS mesurés).
            DeclUsage usage = interpolator.usage;
            uint32_t usageIndex = interpolator.usageIndex;
            if (linkByRegister)
            {
                usage = DeclUsage::TexCoord;
                usageIndex = interpolator.reg;
            }
            CanonicalInterpolator(usage, usageIndex);
            interpolators.emplace(uint32_t(interpolator.reg), fmt::format("o{}{}", USAGE_VARIABLES[uint32_t(usage)], usageIndex));
        }
    }

    if (!isPixelShader)
    {
    #ifdef UNLEASHED_RECOMP
        if (!hasMtxProjection)
            out += "\toPos = 0.0;\n";
    #endif

        for (auto& [usage, usageIndex] : INTERPOLATORS)
            println("\to{}{} = 0.0;", USAGE_VARIABLES[uint32_t(usage)], usageIndex);

        out += "\n";
    }

    for (size_t i = 0; i < 64; i++)
    {
        if (!printedRegisters[i])
        {
            print("\tfloat4 r{} = ", i);
            if (isPixelShader && i == ((shader->fieldC >> 8) & 0xFF))
            {
                out += "xeParamGen(iPos.xy * g_PixelScale - 0.5, iFace ? 1.0 : -1.0);\n";
            }
            else if (ngpuExt && !isPixelShader && i == 0)
            {
                // Indice du sommet (r0.x du materiel), lu par les vfetch hors en-tete (xeRawVertexFetch).
                out += "float4(xeVertexIndex(iVertexId), 0.0, 0.0, 0.0);\n";
            }
            else if (vertexIndexInput && !isPixelShader && i == 0)
            {
                out += "float4(float(iVertexId), 0.0, 0.0, 0.0);\n";
            }
            else
            {
                out += "0.0;\n";
            }
        }
    }
    out += "//@GPR_ARRAY\n";

    out += "\tint a0 = 0;\n";
    out += "\tint aL = 0;\n";
    if (memExportExt)
        out += "//@MEMORY_EXPORT_DECLARATIONS\n";
    out += "//@EXPORT_DECLARATIONS\n";
    out += "\tbool p0 = false;\n";
    out += "\tfloat ps = 0.0;\n";
    if (ngpuExt)
        out += "\tfloat xeFetchIndex = 0.0;\n\tfloat texLod = 0.0;\n\tfloat3 xeGradH = 0.0;\n\tfloat3 xeGradV = 0.0;\n";
#ifdef UNLEASHED_RECOMP
    if (isPixelShader)
        out += "\tfloat2 pixelCoord = 0.0;\n";
#endif

    const be<uint32_t>* code = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + shader->physicalOffset);

    union
    {
        ControlFlowInstruction controlFlow[2];
        struct
        {
            uint32_t code0;
            uint32_t code1;
            uint32_t code2;
            uint32_t code3;
        };
    };

    auto controlFlowCode = code;
    uint32_t instrAddress = 0;
    uint32_t instrSize = shader->size / 12 * 12;
    std::vector<ControlFlowInstruction> controlFlowList;

    while (instrAddress < instrSize)
    {
        code0 = controlFlowCode[0];
        code1 = controlFlowCode[1] & 0xFFFF;
        code2 = (controlFlowCode[1] >> 16) | (controlFlowCode[2] << 16);
        code3 = controlFlowCode[2] >> 16;

        for (auto& cfInstr : controlFlow)
        {
            uint32_t address = 0;
            uint32_t count = 0;

            switch (cfInstr.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cfInstr.exec.address;
                count = cfInstr.exec.count;
                break;

            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cfInstr.condExec.address;
                count = cfInstr.condExec.count;
                break;

            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cfInstr.condExecPred.address;
                count = cfInstr.condExecPred.count;
                break;

            case ControlFlowOpcode::CondJmp:
                ++ifEndLabels[cfInstr.condJmp.address];
                break;
            }
            controlFlowList.push_back(cfInstr);

            if (address != 0)
                instrSize = std::min<uint32_t>(instrSize, address * 12);

            // Bloc exec qui sort du microcode du conteneur (Trials Fusion PS 33753D4E : exec jusqu'a l'instruction 138, microcode de 59) :
            // les instructions lues au-dela du tampon sont arbitraires (HLSL different a chaque execution, « ps = ; », code hors de main,
            // `unknown type name 'r1'` cote dxc). Le shader est ecarte, avec la cause.
            if (uint64_t(address + count) * 12 > shader->size)
            {
                invalid = true;
                invalidReason = fmt::format("microcode tronque : bloc exec {}+{} au-dela de {} instructions", address, count, shader->size / 12);
                return;
            }
        }

        controlFlowCode += 3;
        instrAddress += 12;
    }

    const bool simpleControlFlow = isStructuredControlFlow(controlFlowList);
    std::vector<uint32_t> openLoops;

    if (simpleControlFlow)
    {
        out += '\n';
        indentation = 1;
    }
    else
    {
        // Loop and call stacks of the console, four deep each.
        out += "\n\tint xeLoopAL[4] = { 0, 0, 0, 0 };\n\tint xeLoopLeft[4] = { 0, 0, 0, 0 };\n\tuint xeLoopDepth = 0;\n";
        out += "\tuint xeReturn[4] = { 0, 0, 0, 0 };\n\tuint xeCallDepth = 0;\n";
        out += "\tuint pc = 0;\n";
        out += "\twhile (true)\n";
        out += "\t{\n";
        out += "\t\tswitch (pc)\n";
        out += "\t\t{\n";
    }

    // Test of a boolean constant; `set`: true when the constant must be set.
    const auto boolTest = [&](uint32_t address, bool set)
        {
            // Les 16 premiers booleens de chaque etape vivent dans g_Booleans (bits 0-15 vertex, 16-31 pixel, adresses 128 a 143) ; les autres
            // des 256 de la console dans la table xeBooleanWord (0-127 vertex, 128-255 pixel).
            const char* comparison = set ? "!=" : "==";
            const uint32_t index = isPixelShader && address >= 128 ? address - 128 : address;
            if (index < 16)
            {
                auto findResult = boolConstants.find(address);
                if (findResult != boolConstants.end())
                    return fmt::format("(g_Booleans & {}) {} 0", findResult->second, comparison);
                return fmt::format("(g_Booleans & (1u << {})) {} 0", index + (isPixelShader ? 16 : 0), comparison);
            }
            const uint32_t absolute = isPixelShader && address < 128 ? address + 128 : address;
            return fmt::format("(xeBooleanWord({}) & (1u << {})) {} 0", (absolute >> 5) & 7, absolute & 31, comparison);
        };

    // Whether an exec block guarded by p0 holds an instruction that does not carry that predicate itself (the compiler repeats it on
    // each instruction: the guard then only saves time on the console, and is left out).
    const auto needsPredicateGuard = [&](const ControlFlowCondExecPredInstruction& exec)
        {
            for (uint32_t i = 0; i < exec.count; i++)
            {
                union
                {
                    TextureFetchInstruction fetch;  // same predicate bits as a vertex fetch
                    AluInstruction alu;
                    uint32_t words[3];
                };

                for (uint32_t j = 0; j < 3; j++)
                    words[j] = code[(exec.address + i) * 3 + j];

                bool predicated, condition;
                if ((exec.sequence >> (i * 2)) & 0x1)
                {
                    predicated = fetch.isPredicated;
                    condition = fetch.predCondition;
                }
                else
                {
                    if (alu.vectorWriteMask == 0 && alu.scalarWriteMask == 0 && alu.scalarOpcode == AluScalarOpcode::RetainPrev &&
                        alu.vectorOpcode < AluVectorOpcode::SetpEqPush)
                        continue;  // no effect

                    predicated = alu.isPredicated;
                    condition = alu.predicateCondition;
                }

                if (!predicated || condition != bool(exec.condition))
                    return true;
            }

            return false;
        };

    controlFlowCode = code;
    instrAddress = 0;
    uint32_t pc = 0;

    while (instrAddress < instrSize)
    {
        code0 = controlFlowCode[0];
        code1 = controlFlowCode[1] & 0xFFFF;
        code2 = (controlFlowCode[1] >> 16) | (controlFlowCode[2] << 16);
        code3 = controlFlowCode[2] >> 16;

        for (auto& cfInstr : controlFlow)
        {
            if (!simpleControlFlow)
            {
                indentation = 3;
                println("\t\tcase {}:", pc);
            }
            else
            {
                auto findResult = ifEndLabels.find(pc);
                if (findResult != ifEndLabels.end())
                {
                    for (uint32_t i = 0; i < findResult->second; i++)
                    {
                        --indentation;
                        indent();
                        out += "}\n";
                    }
                }
            }

            ++pc;

            uint32_t address = 0;
            uint32_t count = 0;
            uint32_t sequence = 0;
            bool shouldReturn = false;
            bool shouldCloseCurlyBracket = false;

            const auto openBlock = [&](const std::string& condition)
                {
                    indent();
                    println("if ({})", condition);
                    indent();
                    out += "{\n";
                    ++indentation;
                    shouldCloseCurlyBracket = true;
                };

            switch (cfInstr.opcode)
            {
            case ControlFlowOpcode::Alloc:
                // A new memory export allocation stores the elements written for the one before.
                if (memExportExt && cfInstr.alloc.allocType == 3)
                {
                    indent();
                    out += "//@MEMORY_EXPORT_STORE\n";
                }
                break;

            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cfInstr.exec.address;
                count = cfInstr.exec.count;
                sequence = cfInstr.exec.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::ExecEnd);
                break;

            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cfInstr.condExec.address;
                count = cfInstr.condExec.count;
                sequence = cfInstr.condExec.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::CondExecEnd || cfInstr.opcode == ControlFlowOpcode::CondExecPredCleanEnd);
                // Skipped unless the boolean constant has the expected value (avatar lighting of the Dashboard: with or without shadows).
                openBlock(boolTest(cfInstr.condExec.boolAddress, cfInstr.condExec.condition));
                break;

            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cfInstr.condExecPred.address;
                count = cfInstr.condExecPred.count;
                sequence = cfInstr.condExecPred.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::CondExecPredEnd);
                if (shouldReturn || needsPredicateGuard(cfInstr.condExecPred))
                    openBlock(cfInstr.condExecPred.condition ? "p0" : "!p0");
                break;

            case ControlFlowOpcode::LoopStart:
            {
                // aL starts at the loop constant's start (kept from the outer loop with `repeat`) and moves by its step.
                const uint32_t loop = cfInstr.loopStart.loopId;
                if (simpleControlFlow)
                {
                    openLoops.push_back(pc);
                    indent();
                    out += "{\n";
                    ++indentation;
                    indent();
                    println("int xeOuterLoop{} = aL;", pc);
                    if (!cfInstr.loopStart.isRepeat)
                    {
                        indent();
                        println("aL = i{}.y;", loop);
                    }
                    indent();
                #ifdef UNLEASHED_RECOMP
                    print("[unroll] ");
                #endif
                    println("for (int xeLoop{0} = 0; xeLoop{0} < i{1}.x; ++xeLoop{0}, aL += i{1}.z)", pc, loop);
                    indent();
                    out += "{\n";
                    ++indentation;
                }
                else
                {
                    println("\t\t\tif (i{}.x == 0)\n\t\t\t{{\n\t\t\t\tpc = {};\n\t\t\t\tcontinue;\n\t\t\t}}", loop, uint32_t(cfInstr.loopStart.address));
                    out += "\t\t\txeLoopAL[xeLoopDepth & 3] = aL;\n";
                    println("\t\t\txeLoopLeft[xeLoopDepth & 3] = i{}.x;", loop);
                    out += "\t\t\t++xeLoopDepth;\n";
                    if (!cfInstr.loopStart.isRepeat)
                        println("\t\t\taL = i{}.y;", loop);
                }
                break;
            }

            case ControlFlowOpcode::LoopEnd:
                if (simpleControlFlow)
                {
                    if (cfInstr.loopEnd.isPredicatedBreak)
                    {
                        indent();
                        println("if ({}p0)", cfInstr.loopEnd.condition ? "" : "!");
                        indent();
                        out += "\tbreak;\n";
                    }
                    --indentation;
                    indent();
                    out += "}\n";
                    indent();
                    println("aL = xeOuterLoop{};", openLoops.back());
                    openLoops.pop_back();
                    --indentation;
                    indent();
                    out += "}\n";
                }
                else
                {
                    println("\t\t\tif (--xeLoopLeft[(xeLoopDepth - 1) & 3] > 0{})",
                        !cfInstr.loopEnd.isPredicatedBreak ? "" : cfInstr.loopEnd.condition ? " && !p0" : " && p0");
                    out += "\t\t\t{\n";
                    println("\t\t\t\taL += i{}.z;", uint32_t(cfInstr.loopEnd.loopId));
                    println("\t\t\t\tpc = {};", uint32_t(cfInstr.loopEnd.address));
                    out += "\t\t\t\tcontinue;\n";
                    out += "\t\t\t}\n";
                    out += "\t\t\taL = xeLoopAL[--xeLoopDepth & 3];\n";
                }
                break;

            case ControlFlowOpcode::CondCall:
                if (cfInstr.condCall.isUnconditional)
                    out += "\t\t\t{\n";
                else if (cfInstr.condCall.isPredicated)
                    println("\t\t\tif ({}p0)\n\t\t\t{{", cfInstr.condCall.condition ? "" : "!");
                else
                    println("\t\t\tif ({})\n\t\t\t{{", boolTest(cfInstr.condCall.boolAddress, cfInstr.condCall.condition));
                println("\t\t\t\txeReturn[xeCallDepth & 3] = {};\n\t\t\t\t++xeCallDepth;", pc);
                println("\t\t\t\tpc = {};\n\t\t\t\tcontinue;\n\t\t\t}}", uint32_t(cfInstr.condCall.address));
                break;

            case ControlFlowOpcode::Return:
                out += "\t\t\tif (xeCallDepth != 0)\n\t\t\t{\n\t\t\t\tpc = xeReturn[--xeCallDepth & 3];\n\t\t\t\tcontinue;\n\t\t\t}\n";
                break;

            case ControlFlowOpcode::CondJmp:
            {
                if (cfInstr.condJmp.isUnconditional)
                {
                    assert(!simpleControlFlow);
                    println("\t\t\tpc = {};", uint32_t(cfInstr.condJmp.address));
                    out += "\t\t\tcontinue;\n";
                }
                else
                {
                    indent();
                    if (cfInstr.condJmp.isPredicated)
                    {
                        println("if ({}p0)", cfInstr.condJmp.condition ^ simpleControlFlow ? "" : "!");
                    }
                    else
                    {
                        println("if ({})", boolTest(cfInstr.condJmp.boolAddress, cfInstr.condJmp.condition ^ simpleControlFlow));
                    }

                    if (simpleControlFlow)
                    {
                        indent();
                        out += "{\n";
                        ++indentation;
                    }
                    else
                    {
                        out += "\t\t\t{\n";
                        println("\t\t\t\tpc = {};", uint32_t(cfInstr.condJmp.address));
                        out += "\t\t\t\tcontinue;\n";
                        out += "\t\t\t}\n";
                    }
                }
                break;
            }
            }

            auto instructionCode = code + address * 3;
            
            for (uint32_t i = 0; i < count; i++)
            {
                union
                {
                    VertexFetchInstruction vertexFetch;
                    TextureFetchInstruction textureFetch;
                    AluInstruction alu;
                    struct
                    {
                        uint32_t code0;
                        uint32_t code1;
                        uint32_t code2;
                    };
                };
            
                code0 = instructionCode[0];
                code1 = instructionCode[1];
                code2 = instructionCode[2];
            
                if ((sequence & 0x1) != 0)
                {
                    if (vertexFetch.opcode == FetchOpcode::VertexFetch)
                    {
                        recompile(vertexFetch, address + i);
                    }
                    else
                    {
                    #ifdef UNLEASHED_RECOMP
                        if (textureFetch.constIndex == 10) // g_GISampler
                        {
                            specConstantsMask |= SPEC_CONSTANT_BICUBIC_GI_FILTER;

                            indent();
                            out += "if (g_SpecConstants() & SPEC_CONSTANT_BICUBIC_GI_FILTER)";
                            indent();
                            out += '{';

                            ++indentation;
                            recompile(textureFetch, true);
                            --indentation;

                            indent();
                            out += "}";
                            indent();
                            out += "else";
                            indent();
                            out += '{';

                            ++indentation;
                            recompile(textureFetch, false);
                            --indentation;

                            indent();
                            out += '}';
                        }
                        else
                    #endif
                        {
                            recompile(textureFetch, false);
                        }
                    }
                }
                else
                {
                    recompile(alu);
                }
            
                sequence >>= 2;
                instructionCode += 3;
            }

            if (shouldReturn)
            {
                if (memExportExt)
                {
                    indent();
                    out += "//@MEMORY_EXPORT_STORE\n";
                }

                if (isPixelShader && (pixelOutputs & PIXEL_SHADER_OUTPUT_COLOR0))
                {
                    specConstantsMask |= SPEC_CONSTANT_ALPHA_TEST;

                    indent();
                    out += "[branch] if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TEST)";
                    indent();
                    out += '{';

                    indent();
                    out += "\txeAlphaTest(oC0.w, g_AlphaThreshold);\n";

                    indent();
                    out += "}";

                #ifdef UNLEASHED_RECOMP
                    specConstantsMask |= SPEC_CONSTANT_ALPHA_TO_COVERAGE;

                    indent();
                    out += "else if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TO_COVERAGE)";
                    indent();
                    out += '{';

                    indent();
                    out += "\toC0.w *= 1.0 + computeMipLevel(pixelCoord) * 0.25;\n";
                    indent();
                    out += "\toC0.w = 0.5 + (oC0.w - g_AlphaThreshold) / max(fwidth(oC0.w), 1e-6);\n";

                    indent();
                    out += '}';
                #endif

                }

                if (isPixelShader)
                {
                    if (pixelOutputs & PIXEL_SHADER_OUTPUT_COLOR0)
                    {
                        specConstantsMask |= SPEC_CONSTANT_ALPHA_TO_MASK;
                        indent();
                        out += "[branch] if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TO_MASK)\n";
                        indent();
                        out += "\txeAlphaToMask(oC0.w, iPos.xy * g_PixelScale);\n";
                    }
                    for (uint32_t target = 0; target < 4; ++target)
                    {
                        if (pixelOutputs & (PIXEL_SHADER_OUTPUT_COLOR0 << target))
                            println("\n\t\toC{0} = xeStoreColor(oC{0} * g_ColorScale.{1});", target, "xyzw"[target]);
                    }
                }
                else
                {
                    out += "\n#ifdef __spirv__\n\txeClipDistances(oPos, oClip0, oClip1);\n#endif\n";
                    out += "//@VERTEX_KILL\n";
                #ifdef UNLEASHED_RECOMP
                    if (!hasMtxProjection)
                #endif
                    {
                        // Vertices in window coordinates (PA_CL_VTE_CNTL) are put back through the viewport transform, in every mode
                        // (the host fills the identity when the viewport is on).
                        out += "#ifdef __spirv__\n\toPos.xyz = oPos.xyz * g_ScreenMul + g_ScreenAdd * oPos.w;\n#endif\n";
                        out += "\toPos.xy += g_HalfPixelOffset * oPos.w;\n";
                    }
                }

                if (simpleControlFlow)
                {
                    indent();
                #ifdef UNLEASHED_RECOMP
                    if (hasMtxProjection)
                    {
                        out += "continue;\n";
                    }
                    else
                #endif
                    {
                        out += "return;\n";
                    }
                }
                else
                {
                    out += "\t\t\tbreak;\n";
                }
            }

            if (shouldCloseCurlyBracket)
            {
                --indentation;
                indent();
                out += "}\n";
            }
        }

        controlFlowCode += 3;
        instrAddress += 12;
    }

    if (!simpleControlFlow)
    {
        out += "\t\t\tbreak;\n";
        out += "\t\t}\n";
        out += "\t\tbreak;\n";
        out += "\t}\n";
    }

#ifdef UNLEASHED_RECOMP
    if (hasMtxProjection)
        out += "\t}\n";

    if (!isPixelShader && hasMtxProjection)
        out += "\toPos.xy += g_HalfPixelOffset * oPos.w;\n";
#endif

    out += "}";

    const bool relativeGpr = out.find("xeR[") != std::string::npos;

    // Shaders without memory export carry none of it.
    const auto replaceAll = [&](const std::string& marker, const std::string& text)
    {
        for (size_t at = out.find(marker); at != std::string::npos; at = out.find(marker, at + text.size()))
            out.replace(at, marker.size(), text);
    };
    replaceAll("//@MEMORY_EXPORT_DECLARATIONS", usesMemoryExport ? "\tfloat4 eA = 0.0;\n\tfloat4 eM0 = 0.0, eM1 = 0.0, eM2 = 0.0, eM3 = 0.0, eM4 = 0.0;\n\tuint eMw = 0;" : "");
    replaceAll("//@MEMORY_EXPORT_STORE", usesMemoryExport ? "if (eMw != 0) { memExport(eA, eM0, eM1, eM2, eM3, eM4, eMw); eMw = 0; }" : "");

    std::string declarations;
    if (writesVertexExport)
        declarations += "\tfloat4 xeVertexExport = 0.0;\n";   // x: point size, y: edge flag, z: kill vertex
    if (usesDiscard)
        declarations += "\tfloat4 xeDiscard = 0.0;\n";
    replaceAll("//@EXPORT_DECLARATIONS\n", declarations);
    // Kill vertex (any bit of z but the sign): the primitive is dropped by a NaN position (PA_CL_CLIP_CNTL.VTX_KILL_OR).
    // Taille de point de tout VS, et suppression de sommet : position NaN (un sommet suffit) ou distance d'elimination (tous les sommets).
    std::string vertexEpilogue = writesVertexExport ? "#ifdef __spirv__\n\txePointSizeOutput = xePointSize(xeVertexExport.x);\n\toCull = 0.0;\n#endif\n"
                                                      "\tif ((asuint(xeVertexExport.z) & 0x7FFFFFFF) != 0)\n\t{\n"
                                                      "#ifdef __spirv__\n\t\tif (g_VertexKillAnd != 0)\n\t\t\toCull = -1.0;\n\t\telse\n#endif\n"
                                                      "\t\t\toPos.w = asfloat(0x7FC00000u);\n\t}\n"
                                                    : "#ifdef __spirv__\n\txePointSizeOutput = xePointSize(0.0);\n#endif\n";
    replaceAll("//@VERTEX_KILL\n", vertexEpilogue);
    replaceAll("//@CULL_OUTPUT\n", writesVertexExport ? "\t,out float oCull : SV_CullDistance0\n" : "");

    std::string gprArray;
    if (relativeGpr)
    {
        gprArray = "\tfloat4 xeR[64] = { r0";
        for (int i = 1; i < 64; i++)
            gprArray += fmt::format(", r{}", i);
        gprArray += " };\n";
        for (int i = 0; i < 64; i++)
            gprArray += fmt::format("#define r{0} xeR[{0}]\n", i);
        out += '\n';
        for (int i = 0; i < 64; i++)
            out += fmt::format("#undef r{}\n", i);
    }
    replaceAll("//@GPR_ARRAY\n", gprArray);
}
