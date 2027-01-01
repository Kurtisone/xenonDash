"""XenosRecomp sur des conteneurs synthétiques (même disposition que BuildContainer, games/_generic/native/pm4_gpu.cpp) : sens des
instructions (HLSL produit, accepté par dxc), conteneurs malformés écartés avec une cause lisible, sortie impossible à écrire signalée.
Ignoré sans binaire construit."""
import os
import re
import resource
import shutil
import signal
import struct
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
XR_DIR = os.path.join(ROOT, "ngpu_core", "translator")
XR = os.environ.get("XD_XENOSRECOMP", os.path.join(XR_DIR, "build", "XenosRecomp", "XenosRecomp"))
COMMON = os.path.join(XR_DIR, "XenosRecomp", "shader_common.h")
DXC = os.path.join(XR_DIR, "thirdparty", "dxc-bin", "bin", "x64", "dxc-linux")
LIB = os.path.join(XR_DIR, "thirdparty", "dxc-bin", "lib", "x64")
ENV = dict(os.environ, LD_LIBRARY_PATH=LIB + ":" + os.environ.get("LD_LIBRARY_PATH", ""))

EXEC, EXEC_END, COND_EXEC, PRED_CLEAN_END = 1, 2, 3, 14
LOOP_START, LOOP_END, COND_CALL, RETURN, COND_JMP = 7, 8, 9, 10, 11
CLANG = shutil.which("clang++")

# Ce que le corps d'un pixel shader emploie, en C++ : c[n] indexée vaut n.
PREAMBULE = """#include <cstdio>
#include <cstdlib>
typedef float float2 __attribute__((ext_vector_type(2)));
typedef float float4 __attribute__((ext_vector_type(4)));
typedef int int4 __attribute__((ext_vector_type(4)));
typedef unsigned uint;
struct CubeMapData { int unused; };
float4 iPos, iColor0, iColor1;
""" + "".join(f"float4 iTexCoord{n};\n" for n in range(16)) + "".join(f"int4 i{n};\n" for n in range(16, 32)) + """bool iFace;
float2 g_PixelScale;
uint g_Booleans;
float g_AlphaThreshold;
static float4 xr_crel(int n) { float4 v = float(n); return v; }
static float4 xeStoreColor(float4 c) { return c; }
static void xeAlphaTest(float, float) {}
static void xeAlphaToMask(float, float2) {}
float4 g_ColorScale = 1.0f;
#define SPEC_CONSTANT_ALPHA_TO_MASK 128u
static uint g_SpecConstants() { return 0; }
static float4 max(float4 a, float4 b) { return __builtin_elementwise_max(a, b); }
#define SPEC_CONSTANT_ALPHA_TEST 1u
"""
# Arguments : g_Booleans puis (tours, départ, pas) de i16, i17...
PRINCIPALE = """
int main(int argc, char** argv)
{
    g_Booleans = strtoul(argv[1], nullptr, 0);
    int4* boucles[] = { &i16, &i17, &i18, &i19 };
    for (int n = 0; n < (argc - 2) / 3; n++)
        *boucles[n] = int4{ atoi(argv[2 + 3 * n]), atoi(argv[3 + 3 * n]), atoi(argv[4 + 3 * n]), 0 };
    float4 oC0 = 0.0f;
    shader(oC0);
    printf("%g", oC0.x);
}
"""
ADD, MAX, SETP_EQ_PUSH, KILL_GT, MAXA = 0, 2, 20, 25, 29
RCP, SETP_INV, RETAIN_PREV = 19, 31, 50


def cf(op, adresse, nombre, booleen=0, condition=0):
    return adresse | nombre << 12 | booleen << 34 | condition << 42 | op << 44


def alu(op=MAX, dest=0, masque=0, src=(1, 1, 0), constantes=0, scalaire=RETAIN_PREV, dest_s=0, masque_s=0, export=0, relatif=0, boucle=0):
    """`src` : registres 1 à 3 ; `constantes` : bits 1 et 2 = la source 1 ou 2 est une constante ; `relatif` : idem, indexée par a0
    (par aL avec `boucle`). Registre relatif à aL : +0x40 sur `src` ou `dest`."""
    m0 = dest | dest_s << 8 | export << 15 | masque << 16 | masque_s << 20 | scalaire << 26
    m1 = (relatif != 0 and not boucle) << 29 | (relatif >> 1 & 1) << 30 | (relatif & 1) << 31
    selection = 1 << 29 | (not constantes >> 1 & 1) << 30 | (not constantes & 1) << 31
    return m0, m1, src[2] | src[1] << 8 | src[0] << 16 | op << 24 | selection


def conteneur(controle, instructions, table=None, taille_table=None):
    """Pixel shader (une sortie, oC0). `table` : (premier registre, nombre) d'un tableau de constantes nommé g_Bones."""
    controle = controle + [0] * (len(controle) % 2)
    mots = []
    for a, b in zip(controle[::2], controle[1::2]):
        mots += [a & 0xFFFFFFFF, a >> 32 | (b & 0xFFFF) << 16, b >> 16]
    ucode = struct.pack(f">{len(mots)}I", *mots) + b"".join(struct.pack(">3I", *i) for i in instructions)
    shader = struct.pack(">8I", 0, len(ucode), 0, 0xFF00, 0, 0, 0, 1)
    decalage, donnees = 0, b""
    if table:
        decalage = 0x24 + len(shader)
        donnees = struct.pack(">I7I", 0, 28, 0, 0, 1, 28 if taille_table is None else taille_table, 0, 0)
        donnees += struct.pack(">IHHHHII", 48, 2, table[0], table[1], 0, 0, 0) + b"g_Bones\0"
    virtuel = 0x24 + len(shader) + len(donnees)
    return struct.pack(">9I", 0x102A1100, virtuel, len(ucode), 0, decalage, 0, 0x24, 0, 0) + shader + donnees + ucode


def tfetch(op=1, dest=0, source=1, mag=3, mini=3, niveau_calcule=1, registre=0, biais=0, denorm=0, dim=1, derivees=0):
    """Fetch de texture 2D s0, coordonnées r<source>.xy ; filtres à 3 = ceux de la fetch constant ; `biais` en 1/16 de niveau."""
    m0 = op | source << 5 | dest << 12 | denorm << 25 | 0x24 << 26
    m1 = 0o3210 | mag << 12 | mini << 14 | 3 << 16 | 7 << 18 | niveau_calcule << 28 | registre << 29
    return m0, m1, derivees | (biais & 0x7F) << 2 | dim << 14


def vfetch(dest, source=0, composante=0, emplacement=0, swizzle=0o3210):
    return source << 5 | dest << 12 | 1 << 19 | emplacement << 20 | composante << 30, swizzle, 0


def conteneur_sommets(controle, instructions, elements):
    """Vertex shader. `elements` : (adresse de l'instruction, usage, index d'usage)."""
    controle = controle + [0] * (len(controle) % 2)
    mots = []
    for a, b in zip(controle[::2], controle[1::2]):
        mots += [a & 0xFFFFFFFF, a >> 32 | (b & 0xFFFF) << 16, b >> 16]
    ucode = struct.pack(f">{len(mots)}I", *mots) + b"".join(struct.pack(">3I", *i) for i in instructions)
    shader = struct.pack(">9I", 0, len(ucode), 0, 0, 0, 0, 0, len(elements), 0)
    shader += b"".join(struct.pack(">I", a | u << 12 | i << 16) for a, u, i in elements)
    return struct.pack(">9I", 0x102A1101, 0x24 + len(shader), len(ucode), 0, 0, 0, 0x24, 0, 0) + shader + ucode


def boucle(saut, constante, reprise=0):
    return saut | reprise << 13 | constante << 16 | LOOP_START << 44


def fin_boucle(corps, constante, rupture=0, condition=0):
    return corps | constante << 16 | rupture << 21 | condition << 42 | LOOP_END << 44


def saut(adresse, booleen=None, condition=1, appel=False):
    """Saut ou appel vers l'instruction de contrôle `adresse` : inconditionnel, ou selon un booléen."""
    op = COND_CALL if appel else COND_JMP
    if booleen is None:
        return adresse | 1 << 13 | op << 44
    return adresse | booleen << 34 | condition << 42 | op << 44


def programme(controle, instructions):
    """Pixel shader : les adresses des blocs exec comptent à partir de la première instruction ALU."""
    base = (len(controle) + 1) // 2
    return conteneur([c + base if c >> 44 in (EXEC, EXEC_END) else c for c in controle], instructions)


SORTIE = alu(MAX, masque=0xF, export=1)    # oC0 = r1
RENDRE_R0 = alu(MAX, masque=0xF, export=1, src=(0, 0, 0))
# r0 += c[aL] (vaut aL dans le banc d'exécution).
AJOUTER_AL = alu(ADD, 0, 0xF, (0, 0, 0), constantes=2, relatif=1, boucle=1)


@unittest.skipUnless(os.path.isfile(XR), "XenosRecomp non construit (tools/build_xenosrecomp.sh)")
class Traducteur(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.t = t.name

    def lancer(self, contenus, sortie, env=None, **options):
        """`contenus` : un conteneur (mode fichier), ou {nom: conteneur} (mode dossier, cache de shaders C++)."""
        if isinstance(contenus, dict):
            entree = os.path.join(self.t, "in")
            os.makedirs(entree, exist_ok=True)
        else:
            entree, contenus = os.path.join(self.t, "in.bin"), {"": contenus}
        for nom, contenu in contenus.items():
            with open(os.path.join(entree, nom) if nom else entree, "wb") as f:
                f.write(contenu)
        s = os.path.join(self.t, sortie)
        r = subprocess.run([XR, entree, s, COMMON], capture_output=True, text=True, env=dict(ENV, **(env or {})), timeout=20, **options)
        texte = None
        if os.path.isfile(s):
            with open(s, encoding="utf-8") as f:
                texte = f.read()
        return r, texte

    def executer(self, contenu, boucles=(), booleens=0):
        """oC0.x du pixel shader traduit, exécuté en C++ ; le HLSL est d'abord soumis à dxc."""
        self.corps(contenu)
        with open(os.path.join(self.t, "out.hlsl"), encoding="utf-8") as f:
            corps = f.read().rsplit("out float4 oC0 : SV_Target0)", 1)[1]
        source = PREAMBULE + "void shader(float4& oC0)" + re.sub(r"\[(branch|loop|unroll)\]", "", corps) + PRINCIPALE
        cpp, binaire = os.path.join(self.t, "s.cpp"), os.path.join(self.t, "s")
        with open(cpp, "w", encoding="utf-8") as f:
            f.write(source)
        c = subprocess.run([CLANG, "-std=c++20", "-w", cpp, "-o", binaire], capture_output=True, text=True, timeout=60)
        self.assertEqual(c.returncode, 0, c.stderr[:2000])
        valeurs = [str(v) for b in boucles for v in b]
        return float(subprocess.run([binaire, str(booleens)] + valeurs, capture_output=True, text=True, timeout=10, check=True).stdout)

    def corps(self, contenu, env=None, profil="ps_6_0"):
        """Corps de la fonction principale, une fois dxc satisfait."""
        r, texte = self.lancer(contenu, "out.hlsl", env=env)
        self.assertEqual(r.returncode, 0, r.stderr)
        if os.path.isfile(DXC):
            d = subprocess.run([DXC, "-T", profil, "-HV", "2021", "-all-resources-bound", "-spirv", "-fvk-use-dx-layout",
                                os.path.join(self.t, "out.hlsl"), "-Fo", os.path.join(self.t, "out.spv")],
                               capture_output=True, text=True, env=ENV, timeout=60)
            self.assertEqual(d.returncode, 0, d.stderr[:2000])
        return texte.rsplit("float ps = 0.0;", 1)[1]

    def assertOrdre(self, texte, *morceaux):
        position = 0
        for m in morceaux:
            trouve = texte.find(m, position)
            self.assertNotEqual(trouve, -1, f"« {m} » absent (ou avant le précédent) dans :\n{texte}")
            position = trouve + len(m)

    # ---- flux de contrôle, exécuté ----
    def boucles_imbriquees(self, avant=(), reprise=0):
        """2 boucles : r0 += aL dans l'intérieure (i17), puis une fois par tour de l'extérieure (i16)."""
        n = len(avant)
        return programme(list(avant) + [boucle(n + 6, 16), boucle(n + 4, 17, reprise), cf(EXEC, 0, 1), fin_boucle(n + 2, 17),
                                        cf(EXEC, 1, 1), fin_boucle(n + 1, 16), cf(EXEC_END, 2, 1)], [AJOUTER_AL, AJOUTER_AL, RENDRE_R0])

    @unittest.skipUnless(CLANG, "clang++ absent")
    def test_boucle_depart_et_pas(self):
        """aL vaut départ + tour x pas ; 0 tour saute la boucle."""
        p = programme([boucle(3, 16), cf(EXEC, 0, 1), fin_boucle(1, 16), cf(EXEC_END, 1, 1)], [AJOUTER_AL, RENDRE_R0])
        self.assertEqual(self.executer(p, [(4, 10, 3)]), 10 + 13 + 16 + 19)
        self.assertEqual(self.executer(p, [(3, 20, -2)]), 20 + 18 + 16)
        self.assertEqual(self.executer(p, [(0, 7, 1)]), 0)

    @unittest.skipUnless(CLANG, "clang++ absent")
    def test_boucles_imbriquees(self):
        """La boucle intérieure rend son aL à l'extérieure ; `repeat` la fait partir de celui-ci. Blocs imbriqués ou machine à pc."""
        for avant in ((), (saut(1),)):   # le saut inconditionnel impose la machine à pc
            self.assertEqual(self.executer(self.boucles_imbriquees(avant), [(3, 10, 5), (2, 0, 1)]), 3 * 1 + (10 + 15 + 20))
            self.assertEqual(self.executer(self.boucles_imbriquees(avant, reprise=1), [(3, 10, 5), (2, 99, 1)]),
                             (10 + 11) + (15 + 16) + (20 + 21) + (10 + 15 + 20))
            self.assertEqual(self.executer(self.boucles_imbriquees(avant), [(3, 10, 5), (0, 0, 1)]), 10 + 15 + 20)
            self.assertEqual(("uint pc" in self.corps(self.boucles_imbriquees(avant))), bool(avant))

    @unittest.skipUnless(CLANG, "clang++ absent")
    def test_rupture_de_boucle(self):
        """Fin de boucle prédiquée (p0 faux au départ) : sortie quand p0 vaut la condition."""
        for condition, attendu in ((0, 10), (1, 10 + 11 + 12)):
            for avant in ((), (saut(1),)):
                n = len(avant)
                p = programme(list(avant) + [boucle(n + 3, 16), cf(EXEC, 0, 1), fin_boucle(n + 1, 16, 1, condition), cf(EXEC_END, 1, 1)],
                              [AJOUTER_AL, RENDRE_R0])
                self.assertEqual(self.executer(p, [(3, 10, 1)]), attendu)

    @unittest.skipUnless(CLANG, "clang++ absent")
    def test_saut_hors_d_une_boucle(self):
        """Un saut avant qui traverse une fin de boucle ne s'écrit pas en blocs : machine à pc."""
        p = programme([boucle(4, 16), cf(EXEC, 0, 1), saut(4, booleen=128), fin_boucle(1, 16), cf(EXEC_END, 1, 1)],
                      [AJOUTER_AL, RENDRE_R0])
        self.assertIn("uint pc", self.corps(p))
        self.assertEqual(self.executer(p, [(3, 10, 1)], booleens=1 << 16), 10)
        self.assertEqual(self.executer(p, [(3, 10, 1)]), 10 + 11 + 12)

    @unittest.skipUnless(CLANG, "clang++ absent")
    def test_appel_et_retour(self):
        """ccall empile l'instruction suivante, return y revient ; return hors sous-programme ne fait rien."""
        p = programme([boucle(4, 16), saut(5, appel=True), saut(5, booleen=129, appel=True), fin_boucle(1, 16), cf(EXEC_END, 1, 1),
                       cf(EXEC, 0, 1), RETURN << 44], [AJOUTER_AL, RENDRE_R0])
        self.assertEqual(self.executer(p, [(3, 10, 1)]), 10 + 11 + 12)
        self.assertEqual(self.executer(p, [(3, 10, 1)], booleens=1 << 17), 2 * (10 + 11 + 12))
        seul = programme([RETURN << 44, cf(EXEC, 0, 1), cf(EXEC_END, 1, 1)], [alu(ADD, 0, 0xF, (0, 7, 0), constantes=2, relatif=1, boucle=1), RENDRE_R0])
        self.assertEqual(self.executer(seul), 7)

    @unittest.skipUnless(CLANG, "clang++ absent")
    def test_registre_relatif(self):
        """r[aL + n] en destination et en source (ignoré, c'était r[n])."""
        ecrire = alu(ADD, 0x40 | 10, 0xF, (2, 0, 0), constantes=2, relatif=1, boucle=1)     # r[aL+10] = c[aL]
        lire = alu(ADD, 0, 0xF, (0, 0x40 | 10, 0))                                          # r0 += r[aL+10]
        p = programme([boucle(3, 16), cf(EXEC, 0, 2), fin_boucle(1, 16), cf(EXEC_END, 2, 1)], [ecrire, lire, RENDRE_R0])
        self.assertEqual(self.executer(p, [(4, 1, 2)]), 1 + 3 + 5 + 7)

    # ---- sens des instructions ----
    def test_export_non_declare(self):
        """Un export sans sortie hôte n'écrase pas le registre de même numéro."""
        c = self.corps(conteneur([cf(EXEC_END, 1, 2)], [alu(MAX, 40, 0xF, export=1), SORTIE]))
        self.assertIn("xeDiscard.xyzw = ", c)
        self.assertNotIn("r40.xyzw =", c)

    def spirv(self, profil):
        """Désassemblage du dernier HLSL produit (None sans dxc)."""
        if not os.path.isfile(DXC):
            return None
        d = subprocess.run([DXC, "-T", profil, "-HV", "2021", "-all-resources-bound", "-spirv", "-fvk-use-dx-layout",
                            os.path.join(self.t, "out.hlsl")], capture_output=True, text=True, env=ENV, timeout=60)
        self.assertEqual(d.returncode, 0, d.stderr[:2000])
        return d.stdout

    def test_taille_de_point_et_suppression_en_et(self):
        """Tout VS écrit la taille de point ; la suppression de sommet a son mode « tous les sommets » (distance d'élimination)."""
        p = conteneur_sommets([cf(EXEC_END, 1, 1)], [alu(MAX, 63, 0b0101, export=1)], [])
        c = self.corps(p, profil="vs_6_0")
        self.assertOrdre(c, "xePointSizeOutput = xePointSize(xeVertexExport.x);", "if (g_VertexKillAnd != 0)", "oCull = -1.0;",
                         "oPos.w = asfloat(0x7FC00000u);")
        code = self.spirv("vs_6_0")
        if code is not None:
            for nom in ("PointSize", "CullDistance", "ClipDistance"):
                self.assertIn("BuiltIn " + nom, code)

    def test_sortie_du_pixel_shader(self):
        """Alpha-to-mask, biais d'exposant de la cible et coordonnées de point (registre param_gen)."""
        p = bytearray(conteneur([cf(EXEC_END, 1, 1)], [RENDRE_R0]))  # oC0 = r0, sinon dxc élimine param_gen
        struct.pack_into(">I", p, 0x24 + 12, 0)  # registre param_gen = r0 (0xFF00 : aucun)
        c = self.corps(bytes(p))
        self.assertOrdre(c, "xeAlphaTest(", "xeAlphaToMask(oC0.w, iPos.xy * g_PixelScale);", "oC0 = xeStoreColor(oC0 * g_ColorScale.x);")
        with open(os.path.join(self.t, "out.hlsl"), encoding="utf-8") as f:
            self.assertIn("= xeParamGen(iPos.xy * g_PixelScale - 0.5, iFace ? 1.0 : -1.0);", f.read())
        code = self.spirv("ps_6_0")
        if code is not None:
            self.assertIn("BuiltIn PointCoord", code)

    def test_sommet_supprime(self):
        """Export 63 : un bit de z autre que le signe supprime la primitive (position NaN)."""
        p = conteneur_sommets([cf(EXEC_END, 1, 1)], [alu(MAX, 63, 0b0101, export=1)], [])
        c = self.corps(p, profil="vs_6_0")
        self.assertOrdre(c, "xeVertexExport.xz = ", "if ((asuint(xeVertexExport.z) & 0x7FFFFFFF) != 0)", "oPos.w = asfloat(0x7FC00000u);")

    def test_paire_simultanee(self):
        """Les deux moitiés d'une instruction lisent leurs sources avant que l'une ou l'autre écrive : rcp lit l'ancien r0."""
        c = self.corps(conteneur([cf(EXEC_END, 1, 1)], [alu(ADD, 0, 0xF, (1, 2, 0), scalaire=RCP, dest_s=3, masque_s=1)]))
        self.assertOrdre(c, "xeV.xyzw = r1.xyzw + r2.xyzw;", "rcp(r0.w)", "r0.xyzw = xeV.xyzw;", "r3.x = ps;")

    def test_bloc_conditionnel(self):
        """cexec : le bloc dépend du booléen (adresse 128 = b0 des pixels, bits 16-31 de g_Booleans), pas du prédicat."""
        for adresse, condition, attendu in ((131, 1, "if ((g_Booleans & (1u << 19)) != 0)"), (128, 0, "if ((g_Booleans & (1u << 16)) == 0)")):
            c = self.corps(conteneur([cf(COND_EXEC, 1, 1, adresse, condition), cf(EXEC_END, 2, 0)], [SORTIE]))
            self.assertOrdre(c, attendu, "{", "oC0.xyzw =", "}", "return;")

    def test_fin_conditionnelle(self):
        """cexec_pred_clean_end : ne termine le shader que si le booléen a la valeur demandée."""
        c = self.corps(conteneur([cf(PRED_CLEAN_END, 1, 1, 128, 1), cf(EXEC_END, 1, 1)], [SORTIE]))
        self.assertOrdre(c, "if ((g_Booleans & (1u << 16)) != 0)", "{", "oC0.xyzw =", "return;", "}", "oC0.xyzw =", "return;")

    def test_maxa(self):
        """maxa sans destination : a0 vient de la composante w des sources (`(r1.x).w` était refusé par dxc)."""
        self.assertIn("a0 = (int)clamp(floor(r1.w + 0.5), -256.0, 255.0);", self.corps(conteneur([cf(EXEC_END, 1, 1)], [alu(MAXA)])))

    # ---- lectures de texture ----
    def lecture(self, **champs):
        """Traduction des jeux (XENOS_RECOMP_NGPU, rendu natif)."""
        return self.corps(conteneur([cf(EXEC_END, 1, 1) | 1 << 16], [tfetch(**champs)]), env={"XENOS_RECOMP_NGPU": "1"})

    def test_niveau_de_texture(self):
        """Niveau : celui des dérivées seulement si demandé, plus le registre, plus le biais de l'instruction."""
        for champs, attendu in (({}, r"tfetch2D\(.*float2\(0, 0\)\)"),
                                ({"biais": 8}, r"tfetch2DBias\(.*, 0\.0 \+ \(0\.5\), false\)"),
                                ({"registre": 1}, r"tfetch2DBias\(.*, texLod, false\)"),
                                ({"niveau_calcule": 0}, r"tfetch2DLevel\(.*, 0\.0, false\)"),
                                ({"niveau_calcule": 0, "biais": -16, "denorm": 1}, r"tfetch2D(Level|Denorm)\("),
                                ({"niveau_calcule": 0, "registre": 1}, r"tfetch2DLod\(.*, texLod, false\)")):
            with self.subTest(**champs):
                self.assertRegex(self.lecture(**champs), attendu)

    def test_filtre_point_impose(self):
        """mag et min à 0 dans l'instruction : lecture au centre du texel, même avec un échantillonneur linéaire."""
        self.assertIn("tfetch2DPoint(", self.lecture(mag=0, mini=0))
        self.assertNotIn("tfetch2DPoint(", self.lecture(mag=1, mini=1))
        # Sans LOD calculé, le niveau est passé à l'aide (dxc refusait l'appel : 2 shaders de Trials Fusion ignorés).
        self.assertRegex(self.lecture(mag=0, mini=0, niveau_calcule=0), r"tfetch2DPoint\(.*, 0\.0, false\)")

    def test_gradients(self):
        """getGradients : (ddx u, ddy u, ddx v, ddy v) ; supprimée, la destination gardait son ancienne valeur."""
        self.assertIn("r0.xyzw = float4(ddx_coarse(r1.x), ddy_coarse(r1.x), ddx_coarse(r1.y), ddy_coarse(r1.y)).xyzw;", self.lecture(op=18))

    def test_derivees_du_shader(self):
        """setGradientsH/V gardés, lus par les fetchs à useRegGradients, à l'échelle 2^(registre + biais) ; vertex shader compris."""
        self.assertIn("xeGradH = r1.xyz;", self.lecture(op=25))
        self.assertIn("xeGradV = r1.xyz;", self.lecture(op=26))
        for champs, attendu in (({}, "tfetch2DGrad("), ({"dim": 0}, "tfetch1DGrad("), ({"dim": 2}, "tfetch3DGrad("), ({"dim": 3}, "tfetchCubeGrad(")):
            with self.subTest(**champs):
                c = self.lecture(derivees=1, registre=1, biais=8, **champs)
                self.assertIn(attendu, c)
                self.assertIn("xeGradH, xeGradV, exp2(texLod + (0.5))", c)

    def test_toutes_les_lectures(self):
        """Chaque dimension × niveau × coordonnées, et les requêtes (poids, niveau, bord) : acceptées par dxc."""
        modes = ({}, {"biais": 8}, {"niveau_calcule": 0}, {"niveau_calcule": 0, "registre": 1}, {"derivees": 1})
        lectures = [dict(dim=d, denorm=n, **m) for d in range(4) for n in (0, 1) for m in modes]
        lectures += [dict(op=op, dim=d, denorm=n) for op in (16, 17, 19) for d in range(4) for n in (0, 1)]
        instructions = [tfetch(**l) for l in lectures] + [tfetch(op=25), tfetch(op=26), SORTIE]
        controle = [cf(EXEC, i, min(6, len(instructions) - i)) for i in range(0, len(instructions), 6)]
        controle[-1] += (EXEC_END - EXEC) << 44
        for i, c in enumerate(controle):
            premier = c & 0xFFF
            for j in range((c >> 12) & 7):
                if premier + j < len(lectures) + 2:
                    controle[i] |= 1 << (16 + 2 * j)
        c = self.corps(programme(controle, instructions), env={"XENOS_RECOMP_NGPU": "1"})
        for nom in ("tfetch1D", "tfetch2D", "tfetch3D", "tfetchCube", "getBCF1D", "getBCF2D", "getBCF3D", "getLod2D", "getLod3D",
                    "getLodCube", "getWeights2D", "getWeights3D", "getWeightsCube"):
            self.assertIn(nom, c)

    @unittest.skipUnless(CLANG, "clang++ absent")
    def test_cube_aller_retour(self):
        """cube (tc, sc, 2 ma, face) puis (s, t) = (sc, tc) / |2 ma| + 1,5 : le fetch retrouve la direction, pour les 6 faces."""
        with open(COMMON, encoding="utf-8") as f:
            commun = f.read()
        fonctions = commun[commun.index("float4 cube(float3 direction)"):commun.index("float4 tfetchCube(")]
        source = """#include <cstdio>
typedef float float2 __attribute__((ext_vector_type(2)));
typedef float float3 __attribute__((ext_vector_type(3)));
typedef float float4 __attribute__((ext_vector_type(4)));
typedef unsigned int uint;
float3 abs(float3 v) { return __builtin_elementwise_abs(v); }
float clamp(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
float4 f4(double x, double y, double z, double w) { return float4{float(x), float(y), float(z), float(w)}; }
float3 f3(double x, double y, double z) { return float3{float(x), float(y), float(z)}; }
""" + fonctions.replace("float4(", "f4(").replace("float3(", "f3(") + """
int main()
{
    const float3 d[] = { {2, .5f, -1}, {-2, .5f, 1}, {.5f, 2, -1}, {.5f, -2, 1}, {-1, .5f, 2}, {1, .5f, -2} };
    for (float3 v : d)
    {
        float4 c = cube(v);
        float ma = c.z < 0 ? -c.z : c.z;
        float3 r = xeCubeDirection(float3{c.y / ma + 1.5f, c.x / ma + 1.5f, c.w});
        float3 attendu = v / (ma / 2);
        float3 ecart = abs(r - attendu);
        printf("%d %d\\n", int(c.w), ecart.x + ecart.y + ecart.z < 1e-5f);
    }
}
"""
        cpp, binaire = os.path.join(self.t, "cube.cpp"), os.path.join(self.t, "cube")
        with open(cpp, "w", encoding="utf-8") as f:
            f.write(source)
        c = subprocess.run([CLANG, "-std=c++20", "-w", cpp, "-o", binaire], capture_output=True, text=True, timeout=60)
        self.assertEqual(c.returncode, 0, c.stderr[:2000])
        sortie = subprocess.run([binaire], capture_output=True, text=True, timeout=10, check=True).stdout.split("\n")
        self.assertEqual(sortie[:6], [f"{face} 1" for face in range(6)])

    def test_booleens(self):
        """16 par étape dans g_Booleans, les autres des 256 dans la table (adresses 128-255 : pixel shader)."""
        def corps(adresse):
            return self.corps(conteneur([cf(COND_EXEC + 1, 1, 1, booleen=adresse, condition=1)], [SORTIE]))
        self.assertIn("(g_Booleans & (1u << 19)) != 0", corps(131))
        self.assertIn("(xeBooleanWord(4) & (1u << 16)) != 0", corps(144))
        self.assertIn("(xeBooleanWord(7) & (1u << 31)) != 0", corps(255))

    def test_test_alpha(self):
        """Le test alpha suit la fonction du jeu (masque < = >) : « > 0 » lu comme >= gardait les texels transparents."""
        self.assertIn("xeAlphaTest(oC0.w, g_AlphaThreshold);", self.corps(conteneur([cf(EXEC_END, 1, 1)], [SORTIE])))
        with open(COMMON, encoding="utf-8") as f:
            commun = f.read()
        self.assertIn("uint func = g_SpecConstants() >> SPEC_CONSTANT_ALPHA_FUNC_SHIFT;", commun)

    def test_kill(self):
        """kill sans masque d'écriture : les quatre composantes sont comparées."""
        self.assertIn("clip(any(r1.xyzw > r2.xyzw) ? -1 : 1);", self.corps(conteneur([cf(EXEC_END, 1, 1)], [alu(KILL_GT, src=(1, 2, 0))])))

    def test_setp_push(self):
        """setp_eq_push : prédicat sur w, compteur sur x."""
        c = self.corps(conteneur([cf(EXEC_END, 1, 1)], [alu(SETP_EQ_PUSH, masque=1, src=(1, 2, 0))]))
        self.assertOrdre(c, "p0 = r1.w == 0.0 && r2.w == 0.0;", "r0.x = (r1.x == 0.0 && r2.x == 0.0) ? 0.0 : r1.x + 1.0;")

    def test_setp_inv(self):
        """setp_inv sous un prédicat déjà vrai : ps = 0 dans tous les modes (sinon l'anneau du curseur main du Guide restait plein)."""
        p = conteneur([cf(EXEC_END, 1, 1)], [alu(scalaire=SETP_INV, masque_s=1)])
        for env in ({}, {"XENOS_RECOMP_NGPU": "1"}):
            with self.subTest(env=env):
                self.assertIn("ps = p0 ? 0.0 : (", self.corps(p, env=env))

    def test_constante_relative(self):
        """Seule la source marquée relative est indexée par a0 : c10 reste c10, le tableau nommé est indexé."""
        c = self.corps(conteneur([cf(EXEC_END, 1, 1)], [alu(ADD, 0, 0xF, (10, 20, 0), constantes=3, relatif=2)], table=(20, 8)))
        self.assertIn("r0.xyzw = xr_c10.xyzw + g_Bones(0 + a0).xyzw;", c)

    def test_interpolants_par_registre(self):
        """Clé = microcode : r0 lit TEXCOORD0 (o0 du VS) quelle que soit la sémantique du conteneur ; sans cette clé, la sémantique."""
        c = bytearray(conteneur([cf(EXEC_END, 1, 1)], [SORTIE]))
        virtuel, ombre = struct.unpack_from(">I", c, 4)[0], struct.unpack_from(">I", c, 0x18)[0]
        struct.pack_into(">I", c, ombre + 0x14, 1 << 5)
        c[ombre + 0x20:virtuel] = struct.pack(">I", 0x51)   # TEXCOORD1 dans r0
        struct.pack_into(">I", c, 4, ombre + 0x24)
        for env, attendu in (({}, "iTexCoord1"), ({"XENOS_RECOMP_MICROCODE_KEY": "1"}, "iTexCoord0")):
            with self.subTest(env=env):
                r, hlsl = self.lancer(bytes(c), "lien%d.hlsl" % len(env), env)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn("float4 r0 = %s;" % attendu, hlsl)

    # ---- conteneurs malformés ----
    def refuse(self, contenu, cause):
        r, texte = self.lancer(contenu, "out.hlsl")
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertIn(cause, r.stderr)
        self.assertIsNone(texte)

    def test_indice_de_sommet_calcule(self):
        """Un vfetch lit une entrée de sommet seulement si son indice est r0.x tel que posé par le matériel : une autre composante de
        r0 (feuillage instancié d'Unreal Engine 3) ou r0.x réécrit passent par la lecture indexée."""
        TEXCOORD, NORMALE = 5, 3
        lecture, ecriture = 1, 0
        sequence = sum(t << 2 * i for i, t in enumerate((lecture, lecture, lecture, ecriture, lecture)))
        c = conteneur_sommets([cf(EXEC_END, 1, 5) | sequence << 16],
                              [vfetch(2), vfetch(3, composante=2), vfetch(4, composante=1, emplacement=1), alu(MAX, dest=0, masque=1),
                               vfetch(5, emplacement=2)],
                              [(1, TEXCOORD, 0), (2, TEXCOORD, 1), (3, NORMALE, 0), (5, TEXCOORD, 2)])
        for env in ({}, {"XENOS_RECOMP_NGPU": "1"}):
            with self.subTest(env=env):
                r, hlsl = self.lancer(c, "indice%d.hlsl" % len(env), env)
                self.assertEqual(r.returncode, 0, r.stderr)
                corps = hlsl[hlsl.rindex("void main("):]
                self.assertIn("iTexCoord0 : TEXCOORD0", corps)
                for absente in ("iTexCoord1 :", "iNormal0 :", "iTexCoord2 :"):
                    self.assertNotIn(absente, corps)
                self.assertIn("SV_VertexID", corps)
                self.assertRegex(corps, r"r3\.xyzw = xeIndexedVertexFetch\(1, .*r0\.z")
                self.assertRegex(corps, r"r4\.xyzw = xeIndexedVertexFetch\(2, .*r0\.y")
                self.assertRegex(corps, r"r5\.xyzw = xeIndexedVertexFetch\(3, .*r0\.x")

    def test_plans_de_coupe(self):
        """Tout vertex shader écrit les distances des plans de coupe utilisateur sur la position exportée, avant la mise à l'échelle
        hôte (g_ScreenMul, demi-pixel) ; dxc les accepte, dans les deux modes."""
        c = conteneur_sommets([cf(EXEC_END, 1, 1)], [alu(MAX, dest=62, masque=0xF, export=1)], [])
        for env in ({}, {"XENOS_RECOMP_NGPU": "1"}):
            with self.subTest(env=env):
                r, hlsl = self.lancer(c, "clip%d.hlsl" % len(env), env)
                self.assertEqual(r.returncode, 0, r.stderr)
                corps = hlsl[hlsl.rindex("void main("):]
                self.assertOrdre(corps, "out float4 oClip0 : SV_ClipDistance0", "out float2 oClip1 : SV_ClipDistance1",
                                 "xeClipDistances(oPos, oClip0, oClip1);", "oPos.xy += g_HalfPixelOffset * oPos.w;")
                if os.path.isfile(DXC):
                    spv = os.path.join(self.t, "clip.spv")
                    d = subprocess.run([DXC, "-T", "vs_6_0", "-HV", "2021", "-all-resources-bound", "-spirv", "-fvk-use-dx-layout",
                                        os.path.join(self.t, "clip%d.hlsl" % len(env)), "-Fo", spv],
                                       capture_output=True, text=True, env=ENV, timeout=60)
                    self.assertEqual(d.returncode, 0, d.stderr[:2000])

    def test_exec_hors_du_microcode(self):
        """Trials Fusion, PS 33753D4E… : exec jusqu'à l'instruction 138 pour 59 (HLSL arbitraire autrefois)."""
        self.refuse(conteneur([cf(EXEC_END, 1, 6)], [SORTIE]), "microcode tronque")

    def test_table_de_constantes_fausse(self):
        self.refuse(conteneur([cf(EXEC_END, 1, 1)], [SORTIE], table=(20, 8), taille_table=0x7FFFFFF0), "incohérent")

    def test_conteneur_coupe(self):
        entier = conteneur([cf(EXEC_END, 1, 1)], [SORTIE])
        for taille in (0, 20, 0x24, len(entier) - 4):
            with self.subTest(taille=taille):
                self.refuse(entier[:taille], "")

    def test_dossier(self):
        """Un conteneur faux n'empêche pas les autres ; des tailles nulles n'arrêtent pas le parcours."""
        bon = conteneur([cf(EXEC_END, 1, 1)], [SORTIE])
        faux = conteneur([cf(EXEC_END, 1, 1)], [SORTIE, SORTIE], table=(20, 8), taille_table=0x7FFFFFF0)
        vide = struct.pack(">9I", 0x102A1100, 0, 0, 0, 0, 0, 0x24, 0, 0) + bytes(32)
        r, texte = self.lancer({"a_faux.bin": faux, "b_vide.bin": vide + bon, "c_bon.bin": bon}, "cache.cpp")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("incohérent", r.stdout)
        self.assertIn("g_shaderCacheEntryCount = 1;", texte)

    # ---- écriture impossible ----
    def test_disque_plein(self):
        """Code 1, pas de fichier tronqué, et le cache par shader ne garde rien de faux : la passe suivante est complète."""
        def limite():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (0, resource.getrlimit(resource.RLIMIT_FSIZE)[1]))
        cache = os.path.join(self.t, "cache")
        os.makedirs(cache)
        bon, env = conteneur([cf(EXEC_END, 1, 1)], [SORTIE]), {"XENOS_RECOMP_CACHE_DIR": cache}
        for contenus, sortie in ((bon, "out.hlsl"), ({"a.bin": bon}, "cache.cpp")):
            with self.subTest(sortie=sortie):
                r, texte = self.lancer(contenus, sortie, env, preexec_fn=limite)
                self.assertEqual(r.returncode, 1, r.stderr)
                self.assertIn("écriture impossible", r.stderr)
                self.assertIsNone(texte)
                r, texte = self.lancer(contenus, sortie, env)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertTrue(texte)
        self.assertIn("g_shaderCacheEntryCount = 1;", texte)


if __name__ == "__main__":
    unittest.main()
