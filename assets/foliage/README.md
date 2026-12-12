# Branch atlas

`leaf_atlas.png` is a 1254 × 1254 RGBA texture. The four quadrants hold maple-like foliage, birch-like foliage, spruce and pine in reading order. Keep the transparent margins around each branch cluster when replacing the texture.

The repository build embeds the image in a C++ header. The renderer generates mipmaps on the GPU and leaves the PNG unchanged.
