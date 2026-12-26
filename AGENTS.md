This is a Blood package (`package.blood` + `.blood` files).
Run `blood guide` for syntax/laws, `blood guide std` for typed stdlib signatures, and `blood guide list` for all topics.
Run `blood check` and `blood test --engine vm` after edits (both auto-sync disk).
`blood test --engine vm` runs without Clang; `blood build` needs Clang 16+ (and on Windows: MSVC Build Tools + Windows SDK).
Build: `blood build frame_blood.main -o frame-blood` (or `frame-blood.exe` on Windows).
