// Models from other programs, to replace one of the game's: COLLADA (.dae, as Blender and model rippers
// write it) and Wavefront OBJ. Read: the shape (triangles, corners, texture coordinates, normals), each
// part's material name, picture file and colour, and for models with a skeleton (skinned) the shape in its
// rest pose with the joint that moves each corner most. Effects (shine, special shaders) are not read.
#pragma once

#include <array>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace assets {

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

struct MeshPart {
    std::string material;
    std::string name;  // of the object (COLLADA node or geometry, OBJ "o"/"g") it belongs to
    int image = -1;    // the picture its material shows: an index into Mesh::images, -1 none
    bool has_color = false;
    double color[3] = {1, 1, 1};  // its material's diffuse colour, 0-1, when has_color
    // Per triangle: indices into the mesh's positions, uvs and normals (-1: none), in drawing order.
    std::vector<std::array<int, 3>> pos, uv, nrm;
};

struct Mesh {
    std::vector<Vec3> positions, normals;
    std::vector<std::array<double, 2>> uvs;
    std::vector<MeshPart> parts;
    std::vector<std::string> images;  // picture files as the model file names them (relative to it, or absolute)
    std::vector<std::string> joints;  // a skinned model's joints, by name
    std::vector<int> joint;           // per position: the joint (index into joints) moving it most, -1 none
    size_t triangles() const;
};

// COLLADA 1.4/1.5: every <instance_geometry> of the visual scene with its node transforms (matrix,
// translate, rotate, scale), and every <instance_controller> (a skinned shape) as its joints place it:
// the corners blended by their weights (joint matrix times inverse bind matrix times bind shape matrix).
// Triangles, polylist and polygons (n-gons as fans); Z_UP and X_UP turned to Y_UP. Each material's
// diffuse picture (image init_from) or colour. False with a reason if there is no shape in it.
bool parse_dae(const std::string& text, Mesh& out, std::string& error);
// OBJ: v, vt, vn, f (n-gons as fans, negative indices), o, g, usemtl; with `read` (a file next to the OBJ
// by name, "" if missing) its mtllib files for each material's map_Kd and Kd.
bool parse_obj(const std::string& text, Mesh& out, std::string& error,
               const std::function<std::string(const std::string&)>& read = nullptr);
// By the file's extension (.dae or .obj).
bool load_mesh(const std::filesystem::path& file, Mesh& out, std::string& error);

// Leaves out parts that repeat an earlier part exactly (the same triangles at the same places): models made
// for other consoles often draw one shape twice with two effects. Returns how many went.
int drop_repeated_parts(Mesh& m);
// Leaves out variants: objects whose names differ only in their numbers (Blender's ".001" endings aside)
// and which take up mostly the same space, as models from other games have hands in several poses
// (HandL00 to HandL06) of which the game shows one. The lowest number stays. Returns the names that went.
std::vector<std::string> drop_variant_parts(Mesh& m);
// The picture file a mesh names, found from the model file's folder: as written, or its file name alone
// there ("" if neither exists). Understands file: URLs and %20.
std::filesystem::path find_image(const std::filesystem::path& model_file, const std::string& written);
void mesh_bounds(const Mesh& m, Vec3& lo, Vec3& hi);
// Signed volume from the order of the triangles' corners (positive: counter-clockwise seen from outside).
double mesh_volume(const Mesh& m);
// Normals where a part has none: per corner position, from the triangles around it weighted by their area,
// pointing out of the shape (by the sign of its volume).
void smooth_normals(Mesh& m);

}  // namespace assets
