// An FBX file written by hand for import tests (ASCII, version 7400).
#pragma once

#include <string>

namespace giant::geometry::testing {

// A strip of two quads as Character Creator or 3ds Max would write it:
// centimetres, Z up. Six vertices, 200 cm along X and 50 cm up Z, skinned to
// two bones ("Root" at the origin, "Tip" 100 cm along X, its child): the
// left end all Root's, the right all Tip's, the middle half each. One
// blend shape, "Smile" (its channel "Face.Smile"), moves the top right
// vertex 20 cm toward the viewer (-Y). One material, "Std_Skin_Body"
// (diffuse 0.5, 0.25, 1), with a colour map "textures\skin colour.png" and
// a normal map named outside the folder ("..\Elsewhere\skin_normal.png").
// Two animation stacks, a second long each: "Wave" turns Tip 90 degrees
// about Y, "Grin" takes Smile's weight from 0 to 100.
inline std::string skinned_strip_fbx() {
    return R"fbx(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
	Creator: "Giant test"
}
GlobalSettings:  {
	Version: 1000
	Properties70:  {
		P: "UpAxis", "int", "Integer", "",2
		P: "UpAxisSign", "int", "Integer", "",1
		P: "FrontAxis", "int", "Integer", "",1
		P: "FrontAxisSign", "int", "Integer", "",-1
		P: "CoordAxis", "int", "Integer", "",0
		P: "CoordAxisSign", "int", "Integer", "",1
		P: "UnitScaleFactor", "double", "Number", "",1
	}
}
Objects:  {
	Geometry: 100, "Geometry::Strip", "Mesh" {
		Vertices: *18 {
			a: 0,0,0,100,0,0,200,0,0,0,0,50,100,0,50,200,0,50
		}
		PolygonVertexIndex: *8 {
			a: 0,1,4,-4,1,2,5,-5
		}
		LayerElementUV: 0 {
			Version: 101
			Name: "map1"
			MappingInformationType: "ByPolygonVertex"
			ReferenceInformationType: "Direct"
			UV: *16 {
				a: 0,0,0.5,0,0.5,1,0,1,0.5,0,1,0,1,1,0.5,1
			}
		}
		LayerElementMaterial: 0 {
			Version: 101
			Name: ""
			MappingInformationType: "AllSame"
			ReferenceInformationType: "IndexToDirect"
			Materials: *1 {
				a: 0
			}
		}
		Layer: 0 {
			Version: 100
			LayerElement:  {
				Type: "LayerElementUV"
				TypedIndex: 0
			}
			LayerElement:  {
				Type: "LayerElementMaterial"
				TypedIndex: 0
			}
		}
	}
	Geometry: 101, "Geometry::Smile", "Shape" {
		Version: 100
		Indexes: *1 {
			a: 5
		}
		Vertices: *3 {
			a: 0,-20,0
		}
	}
	Model: 200, "Model::Strip", "Mesh" {
		Version: 232
	}
	Model: 201, "Model::Root", "LimbNode" {
		Version: 232
	}
	Model: 202, "Model::Tip", "LimbNode" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",100,0,0
		}
	}
	Deformer: 300, "Deformer::Skin", "Skin" {
		Version: 101
	}
	Deformer: 301, "SubDeformer::RootCluster", "Cluster" {
		Version: 100
		Indexes: *4 {
			a: 0,3,1,4
		}
		Weights: *4 {
			a: 1,1,0.5,0.5
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
	}
	Deformer: 302, "SubDeformer::TipCluster", "Cluster" {
		Version: 100
		Indexes: *4 {
			a: 2,5,1,4
		}
		Weights: *4 {
			a: 1,1,0.5,0.5
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,-100,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,100,0,0,1
		}
	}
	Deformer: 310, "Deformer::Face", "BlendShape" {
		Version: 100
	}
	Deformer: 311, "SubDeformer::Face.Smile", "BlendShapeChannel" {
		Version: 100
		DeformPercent: 0
		FullWeights: *1 {
			a: 100
		}
	}
	Material: 400, "Material::Std_Skin_Body", "" {
		Version: 102
		ShadingModel: "phong"
		Properties70:  {
			P: "DiffuseColor", "Color", "", "A",0.5,0.25,1
		}
	}
	Texture: 500, "Texture::Colour", "" {
		Type: "TextureVideoClip"
		Version: 202
		TextureName: "Texture::Colour"
		FileName: "C:\Art\Hero\textures\skin colour.png"
		RelativeFilename: "textures\skin colour.png"
	}
	Texture: 501, "Texture::Bumps", "" {
		Type: "TextureVideoClip"
		Version: 202
		TextureName: "Texture::Bumps"
		FileName: "C:\Art\Elsewhere\skin_normal.png"
		RelativeFilename: "..\Elsewhere\skin_normal.png"
	}
	AnimationStack: 600, "AnimStack::Wave", "" {
		Properties70:  {
			P: "LocalStop", "KTime", "Time", "",46186158000
			P: "ReferenceStop", "KTime", "Time", "",46186158000
		}
	}
	AnimationLayer: 601, "AnimLayer::Base", "" {
	}
	AnimationCurveNode: 602, "AnimCurveNode::R", "" {
		Properties70:  {
			P: "d|X", "Number", "", "A",0
			P: "d|Y", "Number", "", "A",0
			P: "d|Z", "Number", "", "A",0
		}
	}
	AnimationCurve: 603, "AnimCurve::", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *2 {
			a: 0,46186158000
		}
		KeyValueFloat: *2 {
			a: 0,90
		}
		KeyAttrFlags: *1 {
			a: 4
		}
		KeyAttrDataFloat: *4 {
			a: 0,0,0,0
		}
		KeyAttrRefCount: *1 {
			a: 2
		}
	}
	AnimationStack: 610, "AnimStack::Grin", "" {
		Properties70:  {
			P: "LocalStop", "KTime", "Time", "",46186158000
			P: "ReferenceStop", "KTime", "Time", "",46186158000
		}
	}
	AnimationLayer: 611, "AnimLayer::Base", "" {
	}
	AnimationCurveNode: 612, "AnimCurveNode::DeformPercent", "" {
		Properties70:  {
			P: "d|DeformPercent", "Number", "", "A",0
		}
	}
	AnimationCurve: 613, "AnimCurve::", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *2 {
			a: 0,46186158000
		}
		KeyValueFloat: *2 {
			a: 0,100
		}
		KeyAttrFlags: *1 {
			a: 4
		}
		KeyAttrDataFloat: *4 {
			a: 0,0,0,0
		}
		KeyAttrRefCount: *1 {
			a: 2
		}
	}
}
Connections:  {
	C: "OO",200,0
	C: "OO",201,0
	C: "OO",202,201
	C: "OO",100,200
	C: "OO",400,200
	C: "OP",500,400, "DiffuseColor"
	C: "OP",501,400, "NormalMap"
	C: "OO",300,100
	C: "OO",301,300
	C: "OO",302,300
	C: "OO",201,301
	C: "OO",202,302
	C: "OO",310,100
	C: "OO",311,310
	C: "OO",101,311
	C: "OO",601,600
	C: "OO",602,601
	C: "OP",602,202, "Lcl Rotation"
	C: "OP",603,602, "d|Y"
	C: "OO",611,610
	C: "OO",612,611
	C: "OP",612,311, "DeformPercent"
	C: "OP",613,612, "d|DeformPercent"
}
)fbx";
}

// The strip's skeleton alone, as Character Creator's "Motion" export writes
// a character's animation (centimetres, Z up, no mesh): "Root", "Tip" 100 cm
// along X under it and "Prop" 30 cm along X under that (the strip has no
// prop). One animation stack, "Reach" (a second long): Tip slides from 100 to
// 150 cm along X.
inline std::string strip_motion_fbx() {
    return R"fbx(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
	Creator: "Giant test"
}
GlobalSettings:  {
	Version: 1000
	Properties70:  {
		P: "UpAxis", "int", "Integer", "",2
		P: "UpAxisSign", "int", "Integer", "",1
		P: "FrontAxis", "int", "Integer", "",1
		P: "FrontAxisSign", "int", "Integer", "",-1
		P: "CoordAxis", "int", "Integer", "",0
		P: "CoordAxisSign", "int", "Integer", "",1
		P: "UnitScaleFactor", "double", "Number", "",1
	}
}
Objects:  {
	NodeAttribute: 700, "NodeAttribute::", "LimbNode" {
		TypeFlags: "Skeleton"
	}
	NodeAttribute: 701, "NodeAttribute::", "LimbNode" {
		TypeFlags: "Skeleton"
	}
	NodeAttribute: 702, "NodeAttribute::", "LimbNode" {
		TypeFlags: "Skeleton"
	}
	Model: 201, "Model::Root", "LimbNode" {
		Version: 232
	}
	Model: 202, "Model::Tip", "LimbNode" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",100,0,0
		}
	}
	Model: 203, "Model::Prop", "LimbNode" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",30,0,0
		}
	}
	AnimationStack: 600, "AnimStack::Reach", "" {
		Properties70:  {
			P: "LocalStop", "KTime", "Time", "",46186158000
			P: "ReferenceStop", "KTime", "Time", "",46186158000
		}
	}
	AnimationLayer: 601, "AnimLayer::Base", "" {
	}
	AnimationCurveNode: 602, "AnimCurveNode::T", "" {
		Properties70:  {
			P: "d|X", "Number", "", "A",100
			P: "d|Y", "Number", "", "A",0
			P: "d|Z", "Number", "", "A",0
		}
	}
	AnimationCurve: 603, "AnimCurve::", "" {
		Default: 100
		KeyVer: 4008
		KeyTime: *2 {
			a: 0,46186158000
		}
		KeyValueFloat: *2 {
			a: 100,150
		}
		KeyAttrFlags: *1 {
			a: 4
		}
		KeyAttrDataFloat: *4 {
			a: 0,0,0,0
		}
		KeyAttrRefCount: *1 {
			a: 2
		}
	}
}
Connections:  {
	C: "OO",201,0
	C: "OO",202,201
	C: "OO",203,202
	C: "OO",700,201
	C: "OO",701,202
	C: "OO",702,203
	C: "OO",601,600
	C: "OO",602,601
	C: "OP",602,202, "Lcl Translation"
	C: "OP",603,602, "d|X"
}
)fbx";
}

// `text` with its first `from` replaced by `to` (unchanged if it is not there).
inline std::string fbx_with(std::string text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    if (at != std::string::npos) text.replace(at, from.size(), to);
    return text;
}

} // namespace giant::geometry::testing
