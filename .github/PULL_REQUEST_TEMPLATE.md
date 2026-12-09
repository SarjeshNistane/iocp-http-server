## What & why

<!-- What does this change do, and why? Link the issue if there is one. -->

## Checklist

- [ ] `ctest --test-dir build -C Release --output-on-failure` passes
- [ ] Frontend rebuilt (`npm --prefix frontend run build`) if `frontend/` changed
- [ ] No new compiler warnings (`/W4` MSVC / `-Wall -Wextra` GCC)
- [ ] `CHANGELOG.md` updated under **[Unreleased]**
- [ ] README/docs updated if endpoints, limits, or behaviour changed
