# Third-Party Files Notice (`vendor/littlefs`)

The five files in this directory (`lfs.h`, `lfs.c`, `lfs_util.h`, `lfs_util.c`, `LICENSE.md`) are vendored unmodified from:

- **Project:** littlefs (`https://github.com/littlefs-project/littlefs`)
- **Upstream Tag:** `v2.11.3`
- **Upstream Commit:** `6cb4e86540eca0d9ba62500a298385c9d863c8be`
- **License:** BSD 3-Clause License (`BSD-3-Clause`, Copyright (c) 2022, The littlefs authors; Copyright (c) 2017, Arm Limited) — see [LICENSE.md](LICENSE.md).

Compiled with `-DLFS_NO_MALLOC -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -DLFS_NO_ASSERT` (zero dynamic heap allocation) for the `0x140000..0x1EFFFF` (`704 KiB`, `176 × 4 KiB`) on-device NOR flash filesystem.
