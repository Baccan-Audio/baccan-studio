# Interface fonts

Baccan Studio draws its interface with two bundled fonts. They are compiled into the binary
(`cmake/embed_file.cmake`), so the application never depends on where data files were installed;
the licences below are installed with the documentation (`share/doc/baccan-studio/fonts`).

| File | Font | Version | Licence | Source |
|---|---|---|---|---|
| `Inter-Regular.ttf`, `Inter-SemiBold.ttf` | Inter, by Rasmus Andersson | 4.1 | SIL Open Font License 1.1 (`Inter-LICENSE.txt`) | <https://github.com/rsms/inter/releases/tag/v4.1> (`Inter-4.1.zip`), unmodified |
| `lucide-subset.ttf` | Lucide icons | 1.84.0 | ISC; the icons derived from Feather are MIT (`Lucide-LICENSE.txt`) | <https://github.com/lucide-icons/lucide/releases/tag/1.84.0> (`lucide-font-1.84.0.zip`), subset |

`lucide-subset.ttf` holds only the icons listed in `icons.txt`. To add an icon, add its Lucide
name to `icons.txt` and run

    tools/subset_icons.py <lucide.ttf> <lucide-codepoints.json>

with the two files from the Lucide font release (needs `fonttools`). It rewrites the subset and
`src/ui/icons.hpp`.

A system sans-serif (Noto Sans, DejaVu Sans or Liberation Sans, when installed) is merged after
Inter for scripts Inter does not cover.

SHA-256 of the files as downloaded:

    9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e  Inter-4.1.zip
    d577b12b1c2beef76a33361e5d477364efb6809f70b4438cd783e50c340ce21b  lucide-font-1.84.0.zip
    40d692fce188e4471e2b3cba937be967878f631ad3ebbbdcd587687c7ebe0c82  Inter-Regular.ttf
    78a843fade9d4612a5567302fb595b56976eb5fcebf4fea5a5912d638bafcde3  Inter-SemiBold.ttf
    262481e844521b326f5ecd053e59b98c8b2da78c8ee1bdbb6e8174305e54935a  Inter-LICENSE.txt
    b495047bd93a9b06913511076f504daba17d5bbeb3e0650f3bb53a4220329c57  Lucide-LICENSE.txt
