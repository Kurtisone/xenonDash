# SPDX-License-Identifier: GPL-3.0-or-later
"""Base commune des bibliothèques des jeux recompilés (tools/game_store.py)."""
import os
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import game_store  # noqa: E402


class GameStoreTest(unittest.TestCase):
    def setUp(self):
        self.home = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.home, True)

    def game(self, name, **files):
        d = os.path.join(self.home, "games", name, "bin")
        os.makedirs(d)
        for n, data in files.items():
            with open(os.path.join(d, n.replace("_so", ".so")), "w") as f:
                f.write(data)
        return d

    def store(self):
        return sorted(os.listdir(os.path.join(self.home, game_store.STORE)))

    def test_identical_libs_share_one_inode_but_not_the_executable(self):
        a = self.game("a", libx_so="lib", xdgame="exe")
        b = self.game("b", libx_so="lib", xdgame="exe")
        self.assertEqual(game_store.share_libs(self.home, a), (1, 0))
        self.assertEqual(game_store.share_libs(self.home, b), (1, 3))
        self.assertTrue(os.path.samefile(os.path.join(a, "libx.so"), os.path.join(b, "libx.so")))
        self.assertFalse(os.path.samefile(os.path.join(a, "xdgame"), os.path.join(b, "xdgame")))
        self.assertEqual(game_store.share_libs(self.home, b), (1, 0))    # deuxième passage : rien à économiser

    def test_other_version_keeps_its_own_entry_and_prune_drops_orphans(self):
        a = self.game("a", libx_so="v1")
        b = self.game("b", libx_so="v2")
        game_store.share_libs(self.home, a)
        game_store.share_libs(self.home, b)
        self.assertEqual(len(self.store()), 2)
        self.assertEqual(game_store.prune(self.home), 0)
        shutil.rmtree(a)
        self.assertEqual(game_store.prune(self.home), 2)
        self.assertEqual(len(self.store()), 1)
        with open(os.path.join(b, "libx.so")) as f:
            self.assertEqual(f.read(), "v2")

    def test_without_hard_links_the_copy_stays(self):
        a = self.game("a", libx_so="lib")
        real = os.link
        self.addCleanup(setattr, os, "link", real)

        def refuse(*_):
            raise PermissionError("pas de lien physique")

        os.link = refuse
        self.assertEqual(game_store.share_libs(self.home, a), (0, 0))
        with open(os.path.join(a, "libx.so")) as f:
            self.assertEqual(f.read(), "lib")


if __name__ == "__main__":
    unittest.main()
