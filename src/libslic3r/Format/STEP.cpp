#include "../libslic3r.h"
#include "../Model.hpp"
#include "../TriangleMesh.hpp"
#include "libslic3r/Thread.hpp"

#include "STEP.hpp"

#include <string>
#include <algorithm>
#include <map>
#include <exception>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/iostream.hpp>
#include <boost/nowide/fstream.hpp>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#ifdef _WIN32
#define DIR_SEPARATOR '\\'
#else
#define DIR_SEPARATOR '/'
#endif

#include "STEPCAFControl_Reader.hxx"
#include "STEPConstruct_ExternRefs.hxx"
#include "BRepMesh_IncrementalMesh.hxx"
#include "Interface_Static.hxx"
#include "XCAFDoc_DocumentTool.hxx"
#include "XCAFDoc_ShapeTool.hxx"
#include "XCAFApp_Application.hxx"
#include "TopoDS_Solid.hxx"
#include "TopoDS_Shell.hxx"
#include "TopoDS_Compound.hxx"
#include "TopoDS_Builder.hxx"
#include "TopoDS.hxx"
#include "TDataStd_Name.hxx"
#include "TCollection_AsciiString.hxx"
#include "TCollection_ExtendedString.hxx"
#include "libslic3r/Utils.hpp"
#include "BRepBuilderAPI_Transform.hxx"
#include "TopExp_Explorer.hxx"
#include "TopExp_Explorer.hxx"
#include "BRep_Tool.hxx"
#include "BRepTools.hxx"
#include <IMeshTools_Parameters.hxx>
#include "libslic3r/Log.hpp"


namespace Slic3r {

// TCollection_AsciiString(ExtendedString) replaces every code point above 255 with NUL,
// so a Chinese name is truncated to an empty string and later replaced by "1".
static std::string step_extended_name_to_utf8(const TCollection_ExtendedString& ext)
{
    const int length = ext.Length();
    if (length <= 0)
        return {};

    bool has_wide_char = false;
    std::string bytes(static_cast<size_t>(length), '\0');
    std::wstring wide;
    wide.reserve(static_cast<size_t>(length));
    for (int i = 1; i <= length; ++i) {
        const unsigned int code = static_cast<unsigned int>(ext.Value(i));
        wide.push_back(static_cast<wchar_t>(code));
        if (code > 0xFFu)
            has_wide_char = true;
        else
            bytes[static_cast<size_t>(i - 1)] = static_cast<char>(code);
    }
    if (has_wide_char)
        return boost::nowide::narrow(wide.c_str());
    if (StepPreProcessor::isUtf8(bytes))
        return bytes;
    // Raw GBK (or the local ANSI code page) stored as single bytes, without STEP \X2\ escapes.
    const std::string decoded = decode_path(bytes.c_str());
    if (!decoded.empty() && StepPreProcessor::isUtf8(decoded))
        return decoded;
    return {};
}

static const char* step_shape_type_to_string(TopAbs_ShapeEnum type)
{
    switch (type) {
    case TopAbs_COMPOUND:  return "COMPOUND";
    case TopAbs_COMPSOLID: return "COMPSOLID";
    case TopAbs_SOLID:     return "SOLID";
    case TopAbs_SHELL:     return "SHELL";
    case TopAbs_FACE:      return "FACE";
    case TopAbs_WIRE:      return "WIRE";
    case TopAbs_EDGE:      return "EDGE";
    case TopAbs_VERTEX:    return "VERTEX";
    case TopAbs_SHAPE:     return "SHAPE";
    default:               return "UNKNOWN";
    }
}

static std::string step_label_name(const Handle(XCAFDoc_ShapeTool)& shapeTool, const TDF_Label& label, const TDF_Label& referredLabel)
{
    std::string name;
    Handle(TDataStd_Name) shapeName;
    if (referredLabel.FindAttribute(TDataStd_Name::GetID(), shapeName) ||
        label.FindAttribute(TDataStd_Name::GetID(), shapeName)) {
        name = step_extended_name_to_utf8(shapeName->Get());
    }
    if (name.empty() || !StepPreProcessor::isUtf8(name))
        name = "<unnamed>";
    return name;
}

static void dump_step_shape_tree_recursive(const Handle(XCAFDoc_ShapeTool)& shapeTool, const TDF_Label& label, int depth)
{
    TDF_Label referredLabel{ label };
    const bool isReference = shapeTool->IsReference(label);
    if (isReference)
        shapeTool->GetReferredShape(label, referredLabel);

    TDF_LabelSequence components;
    const bool hasComponents = shapeTool->GetComponents(referredLabel, components);

    TopoDS_Shape shape;
    bool hasShape = shapeTool->GetShape(referredLabel, shape);
    const char* shapeType = (hasShape && !shape.IsNull()) ? step_shape_type_to_string(shape.ShapeType()) : "NO_SHAPE";

    // trace level so this diagnostic dump stays out of normal (info) logs but is
    // still available in the field by raising the log severity to trace.
    BOOST_LOG_TRIVIAL(trace)
        << "STEP tree: " << std::string(depth * 2, ' ')
        << "- name=\"" << step_label_name(shapeTool, label, referredLabel) << "\""
        << ", type=" << shapeType
        << ", reference=" << (isReference ? "true" : "false")
        << ", components=" << (hasComponents ? components.Length() : 0);

    if (!hasComponents)
        return;

    for (Standard_Integer compIndex = 1; compIndex <= components.Length(); ++compIndex)
        dump_step_shape_tree_recursive(shapeTool, components.Value(compIndex), depth + 1);
}

static std::string step_label_import_name(const Handle(XCAFDoc_ShapeTool)& shapeTool, const TDF_Label& label, const TDF_Label& referredLabel, unsigned int& id)
{
    std::string name;
    Handle(TDataStd_Name) shapeName;
    if (referredLabel.FindAttribute(TDataStd_Name::GetID(), shapeName) ||
        label.FindAttribute(TDataStd_Name::GetID(), shapeName))
        name = step_extended_name_to_utf8(shapeName->Get());

    if (name.empty() || !StepPreProcessor::isUtf8(name))
        name = std::to_string(id++);
    return name;
}

static void collect_step_import_tree_recursive(const Handle(XCAFDoc_ShapeTool)& shapeTool,
                                               const TDF_Label& label,
                                               size_t parent_id,
                                               const std::string& objectName,
                                               const std::string& objectKey,
                                               unsigned int& id,
                                               unsigned int& objectId,
                                               std::vector<StepImportTreeNode>& nodes)
{
    TDF_Label referredLabel{ label };
    const bool isReference = shapeTool->IsReference(label);
    if (isReference)
        shapeTool->GetReferredShape(label, referredLabel);

    TDF_LabelSequence components;
    const bool hasComponents = shapeTool->GetComponents(referredLabel, components);

    TopoDS_Shape shape;
    const bool hasShape = shapeTool->GetShape(referredLabel, shape) && !shape.IsNull();
    const std::string name = step_label_import_name(shapeTool, label, referredLabel, id);

    StepImportTreeNode node;
    node.id              = nodes.size() + 1;
    node.parent_id       = parent_id;
    node.name            = name;
    node.shape_type      = hasShape ? step_shape_type_to_string(shape.ShapeType()) : "NO_SHAPE";
    node.is_reference    = isReference;
    node.has_shape       = hasShape;
    node.component_count = hasComponents ? components.Length() : 0;

    if (hasComponents) {
        node.object_name = name;
        node.object_key  = (objectKey.empty() ? name : objectKey + "/" + name) + "@" + std::to_string(objectId++);
    } else {
        node.object_name = objectName.empty() ? name : objectName;
        node.object_key  = objectKey.empty() ? node.object_name : objectKey;
    }

    nodes.emplace_back(std::move(node));
    if (parent_id > 0 && parent_id <= nodes.size())
        nodes[parent_id - 1].children.emplace_back(nodes.back().id);

    if (!hasComponents)
        return;

    const size_t current_id = nodes.back().id;
    const std::string current_object_key = nodes.back().object_key;
    for (Standard_Integer compIndex = 1; compIndex <= components.Length(); ++compIndex)
        collect_step_import_tree_recursive(shapeTool, components.Value(compIndex), current_id, name, current_object_key, id, objectId, nodes);
}

static std::vector<StepImportTreeNode> collect_step_import_tree(const Handle(XCAFDoc_ShapeTool)& shapeTool)
{
    std::vector<StepImportTreeNode> nodes;
    if (shapeTool.IsNull())
        return nodes;

    TDF_LabelSequence topLevelShapes;
    shapeTool->GetFreeShapes(topLevelShapes);
    unsigned int id{ 1 };
    unsigned int objectId{ 1 };
    for (Standard_Integer iLabel = 1; iLabel <= topLevelShapes.Length(); ++iLabel)
        collect_step_import_tree_recursive(shapeTool, topLevelShapes.Value(iLabel), 0, "", "", id, objectId, nodes);
    return nodes;
}

bool StepPreProcessor::preprocess(const char* path, std::string &output_path)
{
    boost::nowide::ifstream infile(path);
    if (!infile.good()) {
        throw Slic3r::RuntimeError(std::string("Load step file failed.\nCannot open file for reading.\n"));
        return false;
    }

    boost::filesystem::path temp_path(temporary_dir());
    std::string temp_step_path = temp_path.string() + "/temp.step";
    boost::nowide::remove(temp_step_path.c_str());
    boost::nowide::ofstream temp_file(temp_step_path, std::ios::app);
    std::string temp_line;
    while (std::getline(infile, temp_line)) {
        if (m_encode_type == EncodedType::UTF8) {
            //BBS: continue to judge whether is other type
            if (isUtf8(temp_line)) {
                //BBS: do nothing, but must be checked before checking whether is GBK
            }
            //BBS: not utf8, then maybe GBK
            else if (isGBK(temp_line)) {
                m_encode_type = EncodedType::GBK;
            }
            //BBS: not UTF8 and not GBK, then maybe some kind of special encoded type which we can't handle
            // Load the step as UTF and user will see garbage characters in slicer but we have no solution at the moment
            else {
                m_encode_type = EncodedType::OTHER;
            }
        }
        if (m_encode_type == EncodedType::GBK)
            //BBS: transform to UTF8 format if is GBK
            //todo: use gbkToUtf8 function to replace
            temp_file << decode_path(temp_line.c_str()) << std::endl;
        else
            temp_file << temp_line.c_str() << std::endl;
    }
    temp_file.close();
    infile.close();
    if (m_encode_type == EncodedType::GBK) {
        output_path = temp_step_path;
    } else {
        boost::nowide::remove(temp_step_path.c_str());
        output_path = std::string(path);
    }

    return true;
}

bool StepPreProcessor::isUtf8File(const char* path)
{
    boost::nowide::ifstream infile(path);
    if (!infile.good()) {
        throw Slic3r::RuntimeError(std::string("Load step file failed.\nCannot open file for reading.\n"));
        return false;
    }

    std::string temp_line;
    while (std::getline(infile, temp_line)) {
        if (!isUtf8(temp_line)) {
            infile.close();
            return false;
        }
    }

    infile.close();
    return true;
}

bool StepPreProcessor::isUtf8(const std::string str)
{
    size_t num = 0;
    int i = 0;
    while (i < str.length()) {
        if ((str[i] & 0x80) == 0x00) {
            i++;
        } else if ((num = preNum(str[i])) > 2) {
            i++;
            for (int j = 0; j < num - 1; j++) {
                if ((str[i] & 0xc0) != 0x80)
                    return false;
                i++;
            }
        } else {
            return false;
        }
    }
    return true;
}

bool StepPreProcessor::isGBK(const std::string str) {
    size_t i = 0;
    while (i < str.length()) {
        if (str[i] <= 0x7f) {
            i++;
            continue;
        } else {
            if (str[i] >= 0x81 &&
                str[i] <= 0xfe &&
                str[i + 1] >= 0x40 &&
                str[i + 1] <= 0xfe &&
                str[i + 1] != 0xf7) {
                i += 2;
                continue;
            }
            else {
                return false;
            }
        }
    }
    return true;
}

int StepPreProcessor::preNum(const unsigned char byte) {
    unsigned char mask = 0x80;
    int num = 0;
    for (int i = 0; i < 8; i++) {
        if ((byte & mask) == mask) {
            mask = mask >> 1;
            num++;
        } else {
            break;
        }
    }
    return num;
}

static void getNamedSolids(const TopLoc_Location& location,
                           const std::string& objectName,
                           const std::string& objectKey,
                           unsigned int& id,
                           unsigned int& objectId,
                           const Handle(XCAFDoc_ShapeTool) shapeTool,
                           const TDF_Label label,
                           std::vector<NamedSolid>& namedSolids,
                           bool isSplitCompound = false,
                           std::vector<std::string>* unclosed_shells = nullptr) {
    TDF_Label referredLabel{label};
    if (shapeTool->IsReference(label))
        shapeTool->GetReferredShape(label, referredLabel);

    std::string name;
    Handle(TDataStd_Name) shapeName;
    if (referredLabel.FindAttribute(TDataStd_Name::GetID(), shapeName) ||
        label.FindAttribute(TDataStd_Name::GetID(), shapeName))
        name = step_extended_name_to_utf8(shapeName->Get());

    if (name == "" || !StepPreProcessor::isUtf8(name))
        name = std::to_string(id++);
    std::string fullName{name};
    std::string solidObjectName = objectName.empty() ? fullName : objectName;
    std::string solidObjectKey = objectKey.empty() ? solidObjectName : objectKey;

    TopLoc_Location localLocation = location * shapeTool->GetLocation(label);
    TDF_LabelSequence components;
    if (shapeTool->GetComponents(referredLabel, components)) {
        const std::string currentObjectKey = (objectKey.empty() ? fullName : objectKey + "/" + fullName) + "@" + std::to_string(objectId++);
        for (Standard_Integer compIndex = 1; compIndex <= components.Length(); ++compIndex) {
            getNamedSolids(localLocation, fullName, currentObjectKey, id, objectId, shapeTool, components.Value(compIndex), namedSolids, isSplitCompound, unclosed_shells);
        }
    } else {
        TopoDS_Shape shape;
        TopExp_Explorer explorer;
        shapeTool->GetShape(referredLabel, shape);
        TopAbs_ShapeEnum shape_type = shape.ShapeType();
        BRepBuilderAPI_Transform transform(shape, localLocation, Standard_True);
        int                      i = 0;
        switch (shape_type) {
        case TopAbs_COMPOUND:
            if (!isSplitCompound) {
                namedSolids.emplace_back(TopoDS::Compound(transform.Shape()), fullName, solidObjectName, solidObjectKey);
                break;
            }
        case TopAbs_COMPSOLID:
            if (!isSplitCompound) {
                namedSolids.emplace_back(TopoDS::CompSolid(transform.Shape()), fullName, solidObjectName, solidObjectKey);
            } else {
                for (explorer.Init(transform.Shape(), TopAbs_SOLID); explorer.More(); explorer.Next()) {
                    i++;
                    const TopoDS_Shape& currentShape = explorer.Current();
                    namedSolids.emplace_back(TopoDS::Solid(currentShape), fullName + "-SOLID-" + std::to_string(i), solidObjectName, solidObjectKey);
                }
            }
            break;
        case TopAbs_SOLID:
            namedSolids.emplace_back(TopoDS::Solid(transform.Shape()), fullName, solidObjectName, solidObjectKey);
            break;
        case TopAbs_SHELL: {
            const TopoDS_Shape& shellShape = transform.Shape();
            if (!BRep_Tool::IsClosed(shellShape) && unclosed_shells) {
                if (std::find(unclosed_shells->begin(), unclosed_shells->end(), fullName) == unclosed_shells->end())
                    unclosed_shells->push_back(fullName);
            }
            namedSolids.emplace_back(TopoDS::Shell(shellShape), fullName, solidObjectName, solidObjectKey);
            break;
        }
        default:
            break;
        }
    }
}

//bool load_step(const char *path, Model *model, bool& is_cancel,
//               double linear_defletion/*=0.003*/,
//               double angle_defletion/*= 0.5*/,
//               bool isSplitCompound,
//               ImportStepProgressFn stepFn, StepIsUtf8Fn isUtf8Fn, long& mesh_face_num)
//{
//    bool cb_cancel = false;
//    if (stepFn) {
//        stepFn(LOAD_STEP_STAGE_READ_FILE, 0, 1, cb_cancel);
//        is_cancel = cb_cancel;
//        if (cb_cancel) {
//            return false;
//        }
//    }
//
//    if (!StepPreProcessor::isUtf8File(path) && isUtf8Fn)
//        isUtf8Fn(false);
//    std::string file_after_preprocess = std::string(path);
//
//    std::vector<NamedSolid> namedSolids;
//    Handle(TDocStd_Document) document;
//    Handle(XCAFApp_Application) application = XCAFApp_Application::GetApplication();
//    application->NewDocument(file_after_preprocess.c_str(), document);
//    STEPCAFControl_Reader reader;
//    reader.SetNameMode(true);
//    //BBS: Todo, read file is slow which cause the progress_bar no update and gui no response
//    IFSelect_ReturnStatus stat = reader.ReadFile(file_after_preprocess.c_str());
//    if (stat != IFSelect_RetDone || !reader.Transfer(document)) {
//        application->Close(document);
//        throw std::logic_error{ std::string{"Could not read '"} + path + "'" };
//        return false;
//    }
//    Handle(XCAFDoc_ShapeTool) shapeTool = XCAFDoc_DocumentTool::ShapeTool(document->Main());
//    TDF_LabelSequence topLevelShapes;
//    shapeTool->GetFreeShapes(topLevelShapes);
//
//    unsigned int id{1};
//    Standard_Integer topShapeLength = topLevelShapes.Length() + 1;
//    auto stage_unit2 = topShapeLength / LOAD_STEP_STAGE_UNIT_NUM + 1;
//
//    for (Standard_Integer iLabel = 1; iLabel < topShapeLength; ++iLabel) {
//        if (stepFn) {
//            if ((iLabel % stage_unit2) == 0) {
//                stepFn(LOAD_STEP_STAGE_GET_SOLID, iLabel, topShapeLength, cb_cancel);
//                is_cancel = cb_cancel;
//            }
//            if (cb_cancel) {
//                shapeTool.reset(nullptr);
//                application->Close(document);
//                return false;
//            }
//        }
//        getNamedSolids(TopLoc_Location{}, "", id, shapeTool, topLevelShapes.Value(iLabel), namedSolids, isSplitCompound);
//    }
//
//    std::vector<stl_file> stl;
//    stl.resize(namedSolids.size());
//    tbb::parallel_for(tbb::blocked_range<size_t>(0, namedSolids.size()), [&](const tbb::blocked_range<size_t> &range) {
//        for (size_t i = range.begin(); i < range.end(); i++) {
//            BRepMesh_IncrementalMesh mesh(namedSolids[i].solid, linear_defletion, false, angle_defletion, true);
//            // BBS: calculate total number of the nodes and triangles
//            int aNbNodes     = 0;
//            int aNbTriangles = 0;
//            for (TopExp_Explorer anExpSF(namedSolids[i].solid, TopAbs_FACE); anExpSF.More(); anExpSF.Next()) {
//                TopLoc_Location aLoc;
//                Handle(Poly_Triangulation) aTriangulation = BRep_Tool::Triangulation(TopoDS::Face(anExpSF.Current()), aLoc);
//                if (!aTriangulation.IsNull()) {
//                    aNbNodes += aTriangulation->NbNodes();
//                    aNbTriangles += aTriangulation->NbTriangles();
//                }
//            }
//
//            if (aNbTriangles == 0 || aNbNodes == 0)
//                // BBS: No triangulation on the shape.
//                continue;
//
//            stl[i].stats.type                = inmemory;
//            stl[i].stats.number_of_facets    = (uint32_t) aNbTriangles;
//            stl[i].stats.original_num_facets = stl[i].stats.number_of_facets;
//            stl_allocate(&stl[i]);
//
//            std::vector<Vec3f> points;
//            points.reserve(aNbNodes);
//            // BBS: count faces missing triangulation
//            Standard_Integer aNbFacesNoTri = 0;
//            // BBS: fill temporary triangulation
//            Standard_Integer aNodeOffset    = 0;
//            Standard_Integer aTriangleOffet = 0;
//            for (TopExp_Explorer anExpSF(namedSolids[i].solid, TopAbs_FACE); anExpSF.More(); anExpSF.Next()) {
//                const TopoDS_Shape &aFace = anExpSF.Current();
//                TopLoc_Location     aLoc;
//                Handle(Poly_Triangulation) aTriangulation = BRep_Tool::Triangulation(TopoDS::Face(aFace), aLoc);
//                if (aTriangulation.IsNull()) {
//                    ++aNbFacesNoTri;
//                    continue;
//                }
//                // BBS: copy nodes
//                gp_Trsf aTrsf = aLoc.Transformation();
//                for (Standard_Integer aNodeIter = 1; aNodeIter <= aTriangulation->NbNodes(); ++aNodeIter) {
//                    gp_Pnt aPnt = aTriangulation->Node(aNodeIter);
//                    aPnt.Transform(aTrsf);
//                    points.emplace_back(std::move(Vec3f(aPnt.X(), aPnt.Y(), aPnt.Z())));
//                }
//                // BBS: copy triangles
//                const TopAbs_Orientation anOrientation = anExpSF.Current().Orientation();
//                Standard_Integer anId[3] = {};
//                for (Standard_Integer aTriIter = 1; aTriIter <= aTriangulation->NbTriangles(); ++aTriIter) {
//                    Poly_Triangle aTri = aTriangulation->Triangle(aTriIter);
//
//                    aTri.Get(anId[0], anId[1], anId[2]);
//                    if (anOrientation == TopAbs_REVERSED)
//                        std::swap(anId[1], anId[2]);
//                    // BBS: save triangles facets
//                    stl_facet facet;
//                    facet.vertex[0] = points[anId[0] + aNodeOffset - 1].cast<float>();
//                    facet.vertex[1] = points[anId[1] + aNodeOffset - 1].cast<float>();
//                    facet.vertex[2] = points[anId[2] + aNodeOffset - 1].cast<float>();
//                    facet.extra[0]  = 0;
//                    facet.extra[1]  = 0;
//                    stl_normal normal;
//                    stl_calculate_normal(normal, &facet);
//                    stl_normalize_vector(normal);
//                    facet.normal                                      = normal;
//                    stl[i].facet_start[aTriangleOffet + aTriIter - 1] = facet;
//                }
//
//                aNodeOffset += aTriangulation->NbNodes();
//                aTriangleOffet += aTriangulation->NbTriangles();
//            }
//        }
//    });
//
//    if (mesh_face_num != -1) {
//        for (size_t i = 0; i < stl.size(); i++) {
//            // Test for overflow
//            mesh_face_num += stl[i].stats.number_of_facets;
//        }
//        return true;
//    }
//
//    ModelObject *new_object = model->add_object();
//    const char * last_slash = strrchr(path, DIR_SEPARATOR);
//    new_object->name.assign((last_slash == nullptr) ? path : last_slash + 1);
//    new_object->input_file = path;
//
//    auto stage_unit3 = stl.size() / LOAD_STEP_STAGE_UNIT_NUM + 1;
//    for (size_t i = 0; i < stl.size(); i++) {
//        if (stepFn) {
//            if ((i % stage_unit3) == 0) {
//                stepFn(LOAD_STEP_STAGE_GET_MESH, i, stl.size(), cb_cancel);
//                is_cancel = cb_cancel;
//            }
//            if (cb_cancel) {
//                model->delete_object(new_object);
//                shapeTool.reset(nullptr);
//                application->Close(document);
//                return false;
//            }
//        }
//
//        //BBS: maybe mesh is empty from step file. Don't add
//        if (stl[i].stats.number_of_facets > 0) {
//            TriangleMesh triangle_mesh;
//            triangle_mesh.from_stl(stl[i]);
//            ModelVolume* new_volume = new_object->add_volume(std::move(triangle_mesh));
//            new_volume->name = namedSolids[i].name;
//            new_volume->source.input_file = path;
//            new_volume->source.object_idx = (int)model->objects.size() - 1;
//            new_volume->source.volume_idx = (int)new_object->volumes.size() - 1;
//        }
//    }
//
//    shapeTool.reset(nullptr);
//    application->Close(document);
//
//    //BBS: no valid shape from the step, delete the new object as well
//    if (new_object->volumes.size() == 0) {
//        model->delete_object(new_object);
//        return false;
//    }
//
//    return true;
//}

Step::Step(fs::path path, ImportStepProgressFn stepFn, StepIsUtf8Fn isUtf8Fn):
    m_stepFn(stepFn),
    m_utf8Fn(isUtf8Fn)
{
    m_path = path.string();
    m_app->NewDocument(TCollection_ExtendedString("BinXCAF"), m_doc);
}

Step::Step(std::string path, ImportStepProgressFn stepFn, StepIsUtf8Fn isUtf8Fn) :
    m_path(path),
    m_stepFn(stepFn),
    m_utf8Fn(isUtf8Fn)
{
    m_app->NewDocument(TCollection_ExtendedString("BinXCAF"), m_doc);
}

Step::~Step()
{
    m_app->Close(m_doc);
}

void Step::update_process(int load_stage, int current, int total, bool& cancel)
{
    if (m_stepFn) {
        m_stepFn(load_stage, current, total, cancel);
    }
}

// The references STEPCAFControl_Reader::Transfer() would follow: it skips other formats and empty names.
static bool refers_to_other_files(const STEPCAFControl_Reader& reader)
{
    STEPConstruct_ExternRefs refs(reader.Reader().WS());
    refs.LoadExternRefs();
    for (Standard_Integer i = 1; i <= refs.NbExternRefs(); ++i) {
        const Standard_CString name = refs.FileName(i);
        if (name == nullptr || name[0] == '\0')
            continue;
        const Handle(TCollection_HAsciiString) format = refs.Format(i);
        if (format.IsNull())
            return true;
        TCollection_AsciiString format_name = format->String();
        format_name.UpperCase();
        if (format_name == "STEP AP203" || format_name == "STEP AP214")
            return true;
    }
    return false;
}

Step::Step_Status Step::load()
{
    std::atomic<bool> stop_load_flag = false;
    Handle(StepProgressIncdicator) incdicator = new StepProgressIncdicator(stop_load_flag);
    bool task_result = false;
    bool cb_cancel = false;
    int progress = 0;
    bool load_result = false;
    bool is_utf8 = true;
    bool other_files = false;
    std::exception_ptr load_exception;
    auto task = new boost::thread(Slic3r::create_thread([&]() -> void {
        // isUtf8File() streams the whole file line by line; on a large STEP file this alone
        // can take seconds. It used to run on the calling (UI) thread before this background
        // thread was even started, so the UI never got a chance to yield during the scan.
        try {
            is_utf8 = StepPreProcessor::isUtf8File(m_path.c_str());
        } catch (...) {
            load_exception = std::current_exception();
            task_result = true;
            return;
        }
        // Preserve the original behavior: only bail out early when there is actually a
        // callback to report the encoding to; otherwise keep loading regardless of is_utf8
        // (m_utf8Fn is often null, in which case a non-UTF8 file must still be attempted).
        if (!is_utf8 && m_utf8Fn) {
            task_result = true;
            return;
        }

        // Transferred geometry is in cascade units. Force millimeters so a
        // successful load is already in mm and the volume heuristic must not run.
        Interface_Static::SetCVal("xstep.cascade.unit", "MM");
        STEPCAFControl_Reader reader;
        reader.SetNameMode(true);
        IFSelect_ReturnStatus stat = reader.ReadFile(m_path.c_str());
        if (cb_cancel) return;
        progress = 3;
        if (m_refuse_other_files && stat == IFSelect_RetDone && refers_to_other_files(reader)) {
            other_files = true;
            task_result = true;
            return;
        }
        if (stat != IFSelect_RetDone || !reader.Transfer(m_doc, incdicator->Start())) {
            load_result = false;
            task_result = true;
            return;
        }
        m_has_unit = true;
        if (cb_cancel) return;
        progress = 6;
        m_shape_tool = XCAFDoc_DocumentTool::ShapeTool(m_doc->Main());
        TDF_LabelSequence topLevelShapes;
        m_shape_tool->GetFreeShapes(topLevelShapes);
        unsigned int id{ 1 };
        unsigned int objectId{ 1 };
        Standard_Integer topShapeLength = topLevelShapes.Length() + 1;
        for (Standard_Integer iLabel = 1; iLabel < topShapeLength; ++iLabel) {
            if (cb_cancel) return;
            getNamedSolids(TopLoc_Location{}, "", "", id, objectId, m_shape_tool, topLevelShapes.Value(iLabel), m_name_solids, false, &m_unclosed_shells);
        }
        progress = 10;
        load_result = true;
        task_result = true;
    }));
    while (!task_result) {
        boost::this_thread::sleep_for(boost::chrono::milliseconds(200));
        update_process(LOAD_STEP_STAGE_READ_FILE, progress, 10, cb_cancel);
        if (cb_cancel) {
            stop_load_flag.store(true);
            if (task) {
                if (task->joinable()) {
                    task->join();
                    delete task;
                }
            }
            return Step_Status::CANCEL;
        }
    }
    if (task){
        if (task->joinable()) {
            task->join();
            delete task;
        }
    }
    if (load_exception)
        std::rethrow_exception(load_exception);
    if (other_files)
        return Step_Status::REFERS_TO_OTHER_FILES;
    if (!is_utf8 && m_utf8Fn) {
        m_utf8Fn(false);
        return Step_Status::LOAD_ERROR;
    }
    if (load_result) {
        return Step_Status::LOAD_SUCCESS;
    }else {
        return Step_Status::LOAD_ERROR;
    }
}

void Step::dump_structure_tree() const
{
    if (m_shape_tool.IsNull()) {
        BOOST_LOG_TRIVIAL(trace) << "STEP tree: shape tool is null, file may not be loaded. path=" << m_path;
        return;
    }

    TDF_LabelSequence topLevelShapes;
    m_shape_tool->GetFreeShapes(topLevelShapes);
    BOOST_LOG_TRIVIAL(trace) << "STEP tree: begin path=" << m_path << ", top_level_count=" << topLevelShapes.Length();
    for (Standard_Integer iLabel = 1; iLabel <= topLevelShapes.Length(); ++iLabel)
        dump_step_shape_tree_recursive(m_shape_tool, topLevelShapes.Value(iLabel), 0);
    BOOST_LOG_TRIVIAL(trace) << "STEP tree: end path=" << m_path;
}

Step::Step_Status Step::mesh(Model* model,
                             bool& is_cancel,
                             bool isSplitCompound,
                             double linear_defletion/*=0.003*/,
                             double angle_defletion/*= 0.5*/)

{
    bool task_result = false;
    bool cb_cancel = false;
    float progress = .0;
    std::atomic<int> meshed_solid_num = 0;
    std::vector<NamedSolid> namedSolids;
    float progress_2 = .0;
    const char* last_slash = strrchr(m_path.c_str(), DIR_SEPARATOR);
    const std::string fallback_object_name = (last_slash == nullptr) ? m_path.c_str() : last_slash + 1;
    std::vector<ModelObject*> created_objects;
    std::vector<StepImportTreeNode> step_import_tree_nodes;

    auto task = new boost::thread(Slic3r::create_thread([&]() -> void {
        TDF_LabelSequence topLevelShapes;
        m_shape_tool->GetFreeShapes(topLevelShapes);
        step_import_tree_nodes = collect_step_import_tree(m_shape_tool);
        unsigned int id{ 1 };
        unsigned int objectId{ 1 };
        Standard_Integer topShapeLength = topLevelShapes.Length() + 1;

        for (Standard_Integer iLabel = 1; iLabel < topShapeLength; ++iLabel) {
            progress = static_cast<double>(iLabel) / (topShapeLength-1);
            if (cb_cancel) {
                return;
            }
            getNamedSolids(TopLoc_Location{}, "", "", id, objectId, m_shape_tool, topLevelShapes.Value(iLabel), namedSolids, isSplitCompound);
        }

        std::vector<stl_file> stl;
        stl.resize(namedSolids.size());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, namedSolids.size()), [&](const tbb::blocked_range<size_t>& range) {
            for (size_t i = range.begin(); i < range.end(); i++) {
                BRepMesh_IncrementalMesh mesh(namedSolids[i].solid, linear_defletion, false, angle_defletion, true);
                // BBS: calculate total number of the nodes and triangles
                int aNbNodes = 0;
                int aNbTriangles = 0;
                for (TopExp_Explorer anExpSF(namedSolids[i].solid, TopAbs_FACE); anExpSF.More(); anExpSF.Next()) {
                    TopLoc_Location aLoc;
                    Handle(Poly_Triangulation) aTriangulation = BRep_Tool::Triangulation(TopoDS::Face(anExpSF.Current()), aLoc);
                    if (!aTriangulation.IsNull()) {
                        aNbNodes += aTriangulation->NbNodes();
                        aNbTriangles += aTriangulation->NbTriangles();
                    }
                }

                if (aNbTriangles == 0 || aNbNodes == 0)
                    // BBS: No triangulation on the shape.
                    continue;

                stl[i].stats.type = inmemory;
                stl[i].stats.number_of_facets = (uint32_t)aNbTriangles;
                stl[i].stats.original_num_facets = stl[i].stats.number_of_facets;
                stl_allocate(&stl[i]);

                std::vector<Vec3f> points;
                points.reserve(aNbNodes);
                // BBS: count faces missing triangulation
                Standard_Integer aNbFacesNoTri = 0;
                // BBS: fill temporary triangulation
                Standard_Integer aNodeOffset = 0;
                Standard_Integer aTriangleOffet = 0;
                for (TopExp_Explorer anExpSF(namedSolids[i].solid, TopAbs_FACE); anExpSF.More(); anExpSF.Next()) {
                    const TopoDS_Shape& aFace = anExpSF.Current();
                    TopLoc_Location     aLoc;
                    Handle(Poly_Triangulation) aTriangulation = BRep_Tool::Triangulation(TopoDS::Face(aFace), aLoc);
                    if (aTriangulation.IsNull()) {
                        ++aNbFacesNoTri;
                        continue;
                    }
                    // BBS: copy nodes
                    gp_Trsf aTrsf = aLoc.Transformation();
                    for (Standard_Integer aNodeIter = 1; aNodeIter <= aTriangulation->NbNodes(); ++aNodeIter) {
                        gp_Pnt aPnt = aTriangulation->Node(aNodeIter);
                        aPnt.Transform(aTrsf);
                        points.emplace_back(std::move(Vec3f(aPnt.X(), aPnt.Y(), aPnt.Z())));
                    }
                    // BBS: copy triangles
                    const TopAbs_Orientation anOrientation = anExpSF.Current().Orientation();
                    Standard_Integer anId[3] = {};
                    for (Standard_Integer aTriIter = 1; aTriIter <= aTriangulation->NbTriangles(); ++aTriIter) {
                        Poly_Triangle aTri = aTriangulation->Triangle(aTriIter);

                        aTri.Get(anId[0], anId[1], anId[2]);
                        if (anOrientation == TopAbs_REVERSED)
                            std::swap(anId[1], anId[2]);
                        // BBS: save triangles facets
                        stl_facet facet;
                        facet.vertex[0] = points[anId[0] + aNodeOffset - 1].cast<float>();
                        facet.vertex[1] = points[anId[1] + aNodeOffset - 1].cast<float>();
                        facet.vertex[2] = points[anId[2] + aNodeOffset - 1].cast<float>();
                        facet.extra[0] = 0;
                        facet.extra[1] = 0;
                        stl_normal normal;
                        stl_calculate_normal(normal, &facet);
                        stl_normalize_vector(normal);
                        facet.normal = normal;
                        stl[i].facet_start[aTriangleOffet + aTriIter - 1] = facet;
                    }

                    aNodeOffset += aTriangulation->NbNodes();
                    aTriangleOffet += aTriangulation->NbTriangles();
                }
                meshed_solid_num.fetch_add(1, std::memory_order_relaxed);
            }
        });


        std::map<std::string, std::vector<size_t>> object_to_solid_indices;
        std::map<std::string, std::string> object_key_to_name;
        std::map<std::string, int> object_key_to_model_idx;
        std::vector<std::string> object_order;
        for (size_t i = 0; i < stl.size(); i++) {
            progress_2 = static_cast<float>(i) / stl.size();
            if (cb_cancel)
                return;

            //BBS: maybe mesh is empty from step file. Don't add
            if (stl[i].stats.number_of_facets > 0) {
                std::string object_name = namedSolids[i].object_name.empty() ? fallback_object_name : namedSolids[i].object_name;
                std::string object_key = namedSolids[i].object_key.empty() ? object_name : namedSolids[i].object_key;
                if (object_to_solid_indices.find(object_key) == object_to_solid_indices.end()) {
                    object_order.emplace_back(object_key);
                    object_key_to_name[object_key] = object_name;
                }
                object_to_solid_indices[object_key].emplace_back(i);
            }
        }

        for (const std::string& object_key : object_order) {
            if (cb_cancel)
                return;

            ModelObject* new_object = model->add_object();
            created_objects.emplace_back(new_object);
            const std::string& object_name = object_key_to_name[object_key];
            new_object->name = object_name;
            new_object->input_file = m_path.c_str();
            const int object_idx = static_cast<int>(model->objects.size()) - 1;
            object_key_to_model_idx[object_key] = object_idx;
            BOOST_LOG_TRIVIAL(info) << "STEP mesh: create ModelObject name=\"" << new_object->name
                                    << "\", volume_count=" << object_to_solid_indices[object_key].size();

            for (size_t solid_idx : object_to_solid_indices[object_key]) {
                TriangleMesh triangle_mesh;
                triangle_mesh.from_stl(stl[solid_idx]);
                ModelVolume* new_volume = new_object->add_volume(std::move(triangle_mesh));
                new_volume->name = namedSolids[solid_idx].name;
                new_volume->source.input_file = m_path.c_str();
                new_volume->source.object_idx = object_idx;
                new_volume->source.volume_idx = (int)new_object->volumes.size() - 1;
            }
        }
        if (!created_objects.empty()) {
            for (StepImportTreeNode& node : step_import_tree_nodes) {
                auto object_idx_it = object_key_to_model_idx.find(node.object_key);
                if (object_idx_it != object_key_to_model_idx.end())
                    node.model_object_idx = object_idx_it->second;
            }
            model->step_import_path = m_path;
            model->step_import_tree_nodes = std::move(step_import_tree_nodes);
            BOOST_LOG_TRIVIAL(info) << "STEP mesh: record import tree, node_count="
                                    << model->step_import_tree_nodes.size()
                                    << ", object_count=" << created_objects.size();
        }
        task_result = true;
    }));

    while (!task_result) {
        boost::this_thread::sleep_for(boost::chrono::milliseconds(300));
        if (progress_2 > 0) {
            // third progress
            update_process(LOAD_STEP_STAGE_GET_MESH, static_cast<int>(progress_2 * 100), 100, cb_cancel);
        }else {
            if (meshed_solid_num.load()) {
                // second progress
                int meshed_solid = meshed_solid_num.load();
                update_process(LOAD_STEP_STAGE_GET_SOLID, static_cast<int>((float)meshed_solid / namedSolids.size() * 10) + 10, 20, cb_cancel);
            } else {
                // first progress; also fires at progress == 0 so a single-top-level-shape
                // file (or one with a deeply nested assembly) still yields to the UI while
                // getNamedSolids() recurses, instead of leaving this branch silent until the
                // first shape finishes.
                update_process(LOAD_STEP_STAGE_GET_SOLID, static_cast<int>(progress * 10), 20, cb_cancel);
            }
        }

        if (cb_cancel) {
            if (task) {
                if (task->joinable()) {
                    task->join();
                    delete task;
                }
            }
            return Step_Status::CANCEL;
        }
    }
    if (task) {
        if (task->joinable()) {
            task->join();
            delete task;
        }
    }

    //BBS: no valid shape from the step
    if (created_objects.empty()) {
        return Step_Status::MESH_ERROR;
    }
    return Step_Status::MESH_SUCCESS;
}

void Step::clean_mesh_data()
{
    for (const auto& name_solid : m_name_solids) {
        BRepTools::Clean(name_solid.solid);
    }
}

unsigned int Step::get_triangle_num(double linear_defletion, double angle_defletion)
{
    unsigned int tri_num = 0;
    try {
        Handle(StepProgressIncdicator) progress = new StepProgressIncdicator(m_stop_mesh);
        clean_mesh_data();
        IMeshTools_Parameters param;
        param.Deflection = linear_defletion;
        param.Angle = angle_defletion;
        param.InParallel = true;
        for (int i = 0; i < m_name_solids.size(); ++i) {
            BRepMesh_IncrementalMesh mesh(m_name_solids[i].solid, param, progress->Start());
            for (TopExp_Explorer anExpSF(m_name_solids[i].solid, TopAbs_FACE); anExpSF.More(); anExpSF.Next()) {
                TopLoc_Location aLoc;
                Handle(Poly_Triangulation) aTriangulation = BRep_Tool::Triangulation(TopoDS::Face(anExpSF.Current()), aLoc);
                if (!aTriangulation.IsNull()) {
                    tri_num += aTriangulation->NbTriangles();
                }
            }
            if (m_stop_mesh.load()) {
                return 0;
            }
        }
    } catch(Exception e) {
        BOOST_LOG_TRIVIAL(warning) << current_exception_message();
        return 0;
    }
    return tri_num;
}

unsigned int Step::get_triangle_num_tbb(double linear_defletion, double angle_defletion)
{
    unsigned int tri_num = 0;
    clean_mesh_data();
    tbb::parallel_for(tbb::blocked_range<size_t>(0, m_name_solids.size()),
    [&](const tbb::blocked_range<size_t>& range) {
        for (size_t i = range.begin(); i < range.end(); i++) {
            unsigned int solids_tri_num = 0;
            BRepMesh_IncrementalMesh mesh(m_name_solids[i].solid, linear_defletion, false, angle_defletion, true);
            for (TopExp_Explorer anExpSF(m_name_solids[i].solid, TopAbs_FACE); anExpSF.More(); anExpSF.Next()) {
                TopLoc_Location aLoc;
                Handle(Poly_Triangulation) aTriangulation = BRep_Tool::Triangulation(TopoDS::Face(anExpSF.Current()), aLoc);
                if (!aTriangulation.IsNull()) {
                    solids_tri_num += aTriangulation->NbTriangles();
                }
            }
            m_name_solids[i].tri_face_cout = solids_tri_num;
        }

    });
    for (int i = 0; i < m_name_solids.size(); ++i) {
        tri_num += m_name_solids[i].tri_face_cout;
    }
    return tri_num;
}

}; // namespace Slic3r
