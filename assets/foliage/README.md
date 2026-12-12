# Branch atlas

`leaf_atlas.png` is the unmodified output produced with the imagegen skill on
2026-10-04. Four quadrants: maple-like foliage, birch-like foliage, spruce, pine.
The image has real RGBA transparency, not a painted checkerboard. Source is
1254×1254; mipmaps are generated as GPU texture data without modifying this PNG.
Embedding: the build writes it into a header (`build.py` of the repository; `tools/embed_foliage.py` in the
development tree).

## Generation prompt

Use case: photorealistic-natural. Asset type: real-time 3D foliage albedo texture atlas, square image with genuinely transparent alpha background. Make a clean 2 by 2 atlas of FOUR SEPARATE leafy branch clusters, each contained completely within its own equal quadrant with broad transparent margins, no overlap across quadrants. Top left: green maple-like broadleaf twig cluster. Top right: green birch-like small leaves on twigs. Bottom left: spruce needle bough. Bottom right: pine needle bough. Each cluster is a thin mostly flat spray viewed straight on, several naturally branching brown twigs with dozens of individually identifiable leaves or needles, visible leaf veins and irregular silhouettes with real transparent gaps between leaves. Neutral soft diffuse lighting, subtle natural green variation, no baked cast shadows or bright specular highlights. Production game cutout texture, realistic botanical details but clean readable silhouettes suitable for cinematic stylized trees. No whole trees, no pot, no ground, no frame, no text, no labels, no watermark, no checkerboard graphic. Keep every leaf tip inside its quadrant, do not crop any branch at the outer image edges.
