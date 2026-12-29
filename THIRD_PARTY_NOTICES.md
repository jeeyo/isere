# Third-party notices

isère is licensed under [Apache-2.0](LICENSE). This file covers the third-party code that `ISERE_WITH_RAFT` builds in (off by default). The other libraries in `3rdparty/` carry their own licences in their folders.

If you distribute firmware or a binary built with `ISERE_WITH_RAFT`, include this file and the `licenses/` folder with it. isère and your app keep their own licences.

## dqlite (its Raft core)

- Source: <https://github.com/canonical/dqlite>, at the commit of the submodule `3rdparty/dqlite`, unmodified
- Copyright (C) 2017-2025 Canonical Ltd.
- Licence: LGPL-3.0 with a static-linking exception: [`licenses/dqlite-LGPL-3.0.txt`](licenses/dqlite-LGPL-3.0.txt), which builds on the GPL: [`licenses/GPL-3.0.txt`](licenses/GPL-3.0.txt)

This product uses the Raft implementation of dqlite, which is covered by the GNU Lesser General Public License version 3 with that exception. The exception allows linking it statically without providing the application's source or object code. The rest of the LGPL still applies: changes to dqlite's own files must be published under it, and an application's terms may not forbid modifying the dqlite part, or reverse engineering to debug such modifications.

## littlefs

- Source: <https://github.com/littlefs-project/littlefs>, at the commit of the submodule `3rdparty/littlefs`, unmodified
- Copyright (c) 2022, The littlefs authors. Copyright (c) 2017, Arm Limited. All rights reserved.
- Licence: BSD-3-Clause: [`licenses/littlefs-BSD-3-Clause.txt`](licenses/littlefs-BSD-3-Clause.txt)
