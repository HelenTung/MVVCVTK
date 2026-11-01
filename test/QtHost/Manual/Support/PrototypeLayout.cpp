// 测试用途：内嵌原型 layout-schema.json，供参数页按原型字段与顺序渲染；内容不改写。
#include "PrototypeLayout.h"

namespace Manual {
const char* GetPrototypeLayoutSchema()
{
    return R"LAYOUTJSON({
  "version": 1,
  "description": "Native layout reference. Auditable transcription of frozen Task105 delivery; specialized state interactions are C++. No SDK or algorithm implementation.",
  "designSource": "Task105 delivery input/source-manifest.json",
  "pages": {
    "import": {
      "source": "input/preview/index.html:57–59; assets/raw-capabilities.js; assets/raw-import.js",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "import-file",
              "label": "输入文件",
              "default": "600x1800x600.raw"
            },
            {
              "id": "choose-file",
              "label": "选择…",
              "type": "button",
              "primary": false
            },
            {
              "id": "import-value-type",
              "label": "数据类型",
              "default": "Float32",
              "type": "combo",
              "options": [
                [
                  "Int8",
                  "Int8"
                ],
                [
                  "UInt8",
                  "UInt8"
                ],
                [
                  "Int16",
                  "Int16"
                ],
                [
                  "UInt16",
                  "UInt16"
                ],
                [
                  "Int32",
                  "Int32"
                ],
                [
                  "UInt32",
                  "UInt32"
                ],
                [
                  "Int64",
                  "Int64"
                ],
                [
                  "UInt64",
                  "UInt64"
                ],
                [
                  "Float32",
                  "Float32"
                ],
                [
                  "Float64",
                  "Float64"
                ]
              ]
            },
            {
              "id": "import-byte-order",
              "label": "字节序",
              "default": "LittleEndian",
              "type": "modes",
              "options": [
                [
                  "LittleEndian",
                  "小端"
                ],
                [
                  "BigEndian",
                  "大端"
                ]
              ],
              "columns": 2
            }
          ]
        },
        {
          "title": "体素数量",
          "fields": [
            {
              "id": "import-dimension",
              "label": "体素数量",
              "default": [
                "600",
                "1800",
                "600"
              ],
              "type": "vector",
              "rule": "finite"
            }
          ]
        },
        {
          "title": "体素间距 / mm",
          "fields": [
            {
              "id": "import-spacing",
              "label": "体素间距 / mm",
              "default": [
                "0.02",
                "0.02",
                "0.02"
              ],
              "type": "vector",
              "rule": "finite"
            }
          ]
        },
        {
          "title": "空间信息 · LPS",
          "fields": [
            {
              "id": "import-origin",
              "label": "原点 / mm",
              "default": [
                "0",
                "0",
                "0"
              ],
              "type": "vector",
              "rule": "finite"
            },
            {
              "id": "import-direction",
              "label": "3 × 3 方向 · LPS",
              "default": "1 0 0\n0 1 0\n0 0 1",
              "type": "matrix"
            },
            {
              "id": "reset-import-direction",
              "label": "单位矩阵",
              "type": "button",
              "primary": false
            }
          ],
          "collapsed": true
        }
      ],
      "footer": [
        {
          "id": "import-error",
          "label": "",
          "default": "",
          "type": "label"
        },
        {
          "id": "import-action",
          "label": "导入并使用",
          "type": "button",
          "primary": true
        }
      ]
    },
    "artifact": {
      "source": "assets/business.js:574–602; assets/revision-color-surface-part.js",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "artifact-methods",
              "label": "校正操作",
              "default": "Ring",
              "type": "modes",
              "options": [
                [
                  "Ring",
                  "环校正"
                ],
                [
                  "Diffusion",
                  "扩散"
                ],
                [
                  "Combined",
                  "组合"
                ]
              ]
            }
          ]
        },
        {
          "title": "输入",
          "fields": [
            {
              "id": "artifact-source",
              "label": "灰度数据",
              "default": "600x1800x600.raw",
              "type": "reference",
              "kinds": "data",
              "bindingKind": "data"
            },
            {
              "id": "artifact-processing",
              "label": "处理范围 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "不限定 ROI"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ]
            },
            {
              "id": "artifact-protection",
              "label": "保护范围 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "无"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ]
            },
            {
              "id": "artifact-quality",
              "label": "质量采样 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "不限定 ROI"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ]
            }
          ]
        },
        {
          "title": "环校正参数",
          "fields": [
            {
              "id": "artifact-axis",
              "label": "网格轴",
              "default": "Z",
              "type": "combo",
              "options": [
                [
                  "X",
                  "X"
                ],
                [
                  "Y",
                  "Y"
                ],
                [
                  "Z",
                  "Z"
                ]
              ]
            },
            {
              "id": "artifact-index",
              "label": "环中心 U / 体素索引",
              "default": "",
              "rule": "finite"
            },
            {
              "id": "artifact-index-v",
              "label": "环中心 V / 体素索引",
              "default": "",
              "rule": "finite"
            },
            {
              "id": "artifact-low",
              "label": "存储值下限",
              "default": "0",
              "rule": "finite"
            },
            {
              "id": "artifact-high",
              "label": "存储值上限",
              "default": "1",
              "rule": "finite"
            },
            {
              "id": "artifact-ring-threshold",
              "label": "检测阈值",
              "default": "1",
              "rule": "positive"
            },
            {
              "id": "artifact-angle",
              "label": "最小角度 / °",
              "default": "30",
              "rule": "integer",
              "min": 1,
              "max": 180
            },
            {
              "id": "artifact-width",
              "label": "环宽",
              "default": "3",
              "rule": "integer",
              "min": 1,
              "max": 64
            },
            {
              "id": "artifact-strength",
              "label": "强度",
              "default": "1",
              "rule": "finite",
              "min": 0,
              "max": 1
            }
          ],
          "when": {
            "artifact-methods": [
              "Ring",
              "Combined"
            ]
          }
        },
        {
          "title": "环校正条件",
          "fields": [
            {
              "id": "artifact-boundary",
              "label": "边界方式",
              "default": "Wrap",
              "type": "combo",
              "options": [
                [
                  "Wrap",
                  "环绕"
                ],
                [
                  "Reflect",
                  "反射"
                ]
              ]
            },
            {
              "id": "artifact-max-correction",
              "label": "最大校正量",
              "default": "1",
              "rule": "positive"
            }
          ],
          "collapsed": true,
          "when": {
            "artifact-methods": [
              "Ring",
              "Combined"
            ]
          }
        },
        {
          "title": "扩散参数",
          "fields": [
            {
              "id": "artifact-iterations",
              "label": "迭代次数",
              "default": "4",
              "rule": "integer",
              "min": 1,
              "max": 16
            },
            {
              "id": "artifact-diffusion-threshold",
              "label": "扩散阈值",
              "default": "1",
              "rule": "positive"
            },
            {
              "id": "artifact-factor",
              "label": "扩散系数",
              "default": "0.25",
              "rule": "finite",
              "min": 0,
              "max": 1
            },
            {
              "id": "artifact-slab",
              "label": "分块深度",
              "default": "8",
              "rule": "integer",
              "min": 1,
              "max": 1024
            }
          ],
          "when": {
            "artifact-methods": [
              "Diffusion",
              "Combined"
            ]
          }
        }
      ],
      "footer": [
        {
          "id": "artifact-generate",
          "label": "生成校正候选",
          "type": "button",
          "primary": true
        }
      ]
    },
    "roi": {
      "source": "input/preview/index.html:60–83; assets/revision-spatial.js; assets/revision-roi-expression.js",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "roi-task",
              "label": "",
              "default": "create",
              "type": "modes",
              "options": [
                [
                  "create",
                  "新建"
                ],
                [
                  "edit",
                  "编辑"
                ],
                [
                  "operation",
                  "运算"
                ]
              ]
            }
          ]
        },
        {
          "title": "世界 RAS / mm",
          "fields": [
            {
              "id": "roi-shape",
              "label": "形状",
              "default": "Box",
              "type": "combo",
              "options": [
                [
                  "Box",
                  "ROI盒"
                ],
                [
                  "Sphere",
                  "球"
                ],
                [
                  "Cylinder",
                  "圆柱"
                ],
                [
                  "Ellipsoid",
                  "椭球"
                ],
                [
                  "HalfSpace",
                  "半空间"
                ],
                [
                  "EllipticCylinder",
                  "椭圆柱"
                ],
                [
                  "Contour",
                  "轮廓"
                ],
                [
                  "ProjectedContour",
                  "投影轮廓"
                ],
                [
                  "Brush",
                  "笔刷"
                ],
                [
                  "MaskReference",
                  "掩膜引用"
                ]
              ]
            },
            {
              "id": "roi-center",
              "label": "中心 / mm",
              "default": [
                "0",
                "0",
                "0"
              ],
              "type": "vector",
              "rule": "finite"
            },
            {
              "id": "roi-size",
              "label": "全尺寸 / mm",
              "default": [
                "80",
                "120",
                "60"
              ],
              "type": "vector",
              "when": {
                "roi-shape": [
                  "Box",
                  "Ellipsoid",
                  "EllipticCylinder"
                ]
              },
              "rule": "finite"
            },
            {
              "id": "roi-radius",
              "label": "半径 / mm",
              "default": "30",
              "rule": "positive",
              "when": {
                "roi-shape": [
                  "Sphere",
                  "Cylinder",
                  "Brush"
                ]
              }
            },
            {
              "id": "roi-height",
              "label": "高度 / mm",
              "default": "80",
              "rule": "positive",
              "when": {
                "roi-shape": [
                  "Cylinder",
                  "EllipticCylinder"
                ]
              }
            },
            {
              "id": "roi-axis",
              "label": "轴向",
              "default": [
                "0",
                "0",
                "1"
              ],
              "type": "vector",
              "when": {
                "roi-shape": [
                  "Cylinder",
                  "EllipticCylinder"
                ]
              },
              "rule": "finite"
            },
            {
              "id": "roi-normal",
              "label": "平面法向 / 无单位",
              "default": [
                "0",
                "0",
                "1"
              ],
              "type": "vector",
              "rule": "finite",
              "when": {
                "roi-shape": "HalfSpace"
              }
            },
            {
              "id": "roi-contour",
              "label": "轮廓点 / mm",
              "default": "",
              "type": "matrix",
              "when": {
                "roi-shape": [
                  "Contour",
                  "ProjectedContour"
                ]
              }
            },
            {
              "id": "roi-mask-reference",
              "label": "掩膜引用",
              "default": "",
              "type": "reference",
              "kinds": "labels",
              "when": {
                "roi-shape": "MaskReference"
              }
            }
          ],
          "when": {
            "roi-task": [
              "create",
              "edit"
            ]
          }
        },
        {
          "title": "目标",
          "fields": [
            {
              "id": "roi-edit-target",
              "label": "编辑目标",
              "default": "",
              "type": "reference",
              "kinds": "roi",
              "bindingKind": ""
            }
          ],
          "when": {
            "roi-task": "edit"
          }
        },
        {
          "title": "ROI运算",
          "fields": [
            {
              "id": "roi-family",
              "label": "",
              "default": "set",
              "type": "modes",
              "options": [
                [
                  "set",
                  "ROI间运算"
                ],
                [
                  "morphology",
                  "形态学"
                ]
              ],
              "columns": 2
            },
            {
              "id": "roi-expression-input",
              "label": "ROI / 分组",
              "default": "",
              "type": "reference",
              "kinds": "roi group"
            },
            {
              "id": "roi-expression-add",
              "label": "加入运算",
              "type": "button",
              "primary": false
            },
            {
              "id": "roi-expression-group",
              "label": "将勾选项组成运算块",
              "type": "button",
              "primary": false
            },
            {
              "id": "roi-operation",
              "label": "集合运算",
              "default": "Union",
              "type": "modes",
              "options": [
                [
                  "Union",
                  "并集"
                ],
                [
                  "Intersection",
                  "交集"
                ],
                [
                  "Difference",
                  "差集 A − B"
                ]
              ],
              "when": {
                "roi-family": "set"
              }
            },
            {
              "id": "roi-morphology",
              "label": "形态操作",
              "default": "Dilate",
              "type": "modes",
              "options": [
                [
                  "Dilate",
                  "膨胀"
                ],
                [
                  "Erode",
                  "腐蚀"
                ],
                [
                  "Open",
                  "开"
                ],
                [
                  "Close",
                  "闭"
                ]
              ],
              "columns": 2,
              "when": {
                "roi-family": "morphology"
              }
            },
            {
              "id": "roi-morph-radius",
              "label": "半径",
              "default": "2",
              "rule": "positive",
              "when": {
                "roi-family": "morphology"
              }
            },
            {
              "id": "roi-morph-unit",
              "label": "单位",
              "default": "mm",
              "type": "combo",
              "options": [
                [
                  "mm",
                  "mm"
                ],
                [
                  "voxel",
                  "体素"
                ]
              ],
              "when": {
                "roi-family": "morphology"
              }
            },
            {
              "id": "roi-expression",
              "label": "运算对象",
              "default": "",
              "type": "multi",
              "options": [
                [
                  "box",
                  "ROI盒1"
                ],
                [
                  "sphere",
                  "ROI球1"
                ],
                [
                  "ellipsoid",
                  "ROI椭球1"
                ]
              ]
            }
          ],
          "when": {
            "roi-task": "operation"
          }
        },
        {
          "title": "方向与变换",
          "fields": [
            {
              "id": "roi-direction",
              "label": "3 × 3 方向",
              "default": "1 0 0\n0 1 0\n0 0 1",
              "type": "matrix"
            },
            {
              "id": "roi-transform",
              "label": "4 × 4 变换",
              "default": "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1",
              "type": "matrix"
            }
          ],
          "collapsed": true
        },
        {
          "title": "命名",
          "fields": [
            {
              "id": "roi-name",
              "label": "名称",
              "default": "ROI盒2"
            }
          ]
        }
      ],
      "footer": [
        {
          "id": "roi-save",
          "label": "保存 ROI",
          "type": "button",
          "primary": true
        },
        {
          "id": "roi-save-copy",
          "label": "另存为新 ROI",
          "type": "button",
          "primary": false
        }
      ]
    },
    "crop": {
      "source": "assets/business.js:610; assets/revision-crop.js:39–50",
      "groups": [
        {
          "title": "保留方式",
          "fields": [
            {
              "id": "crop-keep",
              "label": "",
              "default": "KeepInside",
              "type": "modes",
              "options": [
                [
                  "KeepInside",
                  "保留内部"
                ],
                [
                  "RemoveInside",
                  "保留外部"
                ]
              ],
              "columns": 2
            }
          ]
        },
        {
          "title": "裁切形状",
          "fields": [
            {
              "id": "crop-shape",
              "label": "",
              "default": "Box",
              "type": "modes",
              "options": [
                [
                  "Box",
                  "盒形"
                ],
                [
                  "Plane",
                  "平面"
                ],
                [
                  "Sphere",
                  "球形"
                ],
                [
                  "Cylinder",
                  "圆柱"
                ]
              ],
              "columns": 2
            }
          ]
        },
        {
          "title": "精确参数",
          "fields": [
            {
              "id": "crop-center",
              "label": "位置 / mm",
              "default": [
                "0",
                "0",
                "0"
              ],
              "type": "vector",
              "rule": "finite"
            },
            {
              "id": "crop-size",
              "label": "尺寸 / mm",
              "default": [
                "80",
                "100",
                "60"
              ],
              "type": "vector",
              "rule": "positive",
              "when": {
                "crop-shape": "Box"
              }
            },
            {
              "id": "crop-radius",
              "label": "半径 / mm",
              "default": "30",
              "rule": "positive",
              "when": {
                "crop-shape": [
                  "Sphere",
                  "Cylinder"
                ]
              }
            },
            {
              "id": "crop-height",
              "label": "高度 / mm",
              "default": "80",
              "rule": "positive",
              "when": {
                "crop-shape": "Cylinder"
              }
            },
            {
              "id": "crop-angles",
              "label": "绕 X / Y / Z 的角度 / °",
              "default": [
                "0",
                "0",
                "0"
              ],
              "type": "vector",
              "rule": "finite",
              "when": {
                "crop-shape": [
                  "Box",
                  "Plane",
                  "Cylinder"
                ]
              }
            }
          ],
          "collapsed": true
        }
      ],
      "footer": [
        {
          "id": "crop-preview",
          "label": "预览",
          "type": "button",
          "primary": false
        },
        {
          "id": "crop-build",
          "label": "确认",
          "type": "button",
          "primary": true
        },
        {
          "id": "crop-save-roi",
          "label": "保存为ROI",
          "type": "button",
          "primary": false
        }
      ]
    },
    "surface": {
      "source": "assets/business.js:128–135; assets/revision-color-surface-part.js:9–107",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "surface-source",
              "label": "阈值来源",
              "default": "auto",
              "type": "combo",
              "options": [
                [
                  "auto",
                  "自动估计"
                ],
                [
                  "manual",
                  "手动输入"
                ]
              ]
            }
          ]
        },
        {
          "title": "手动灰度",
          "fields": [
            {
              "id": "surface-iso",
              "label": "初始 ISO",
              "default": "",
              "rule": "finite"
            },
            {
              "id": "surface-low",
              "label": "背景灰度",
              "default": "",
              "rule": "finite"
            },
            {
              "id": "surface-high",
              "label": "材料灰度",
              "default": "",
              "rule": "finite"
            }
          ],
          "when": {
            "surface-source": "manual"
          }
        },
        {
          "title": "保留范围",
          "fields": [
            {
              "id": "surface-components",
              "label": "",
              "default": "All",
              "type": "modes",
              "options": [
                [
                  "All",
                  "全部"
                ],
                [
                  "Largest",
                  "最大部分"
                ],
                [
                  "Seeded",
                  "点选部分"
                ]
              ]
            },
            {
              "id": "surface-seed-point",
              "label": "拾取位置 / 模型长度单位",
              "default": [
                "",
                "",
                ""
              ],
              "type": "vector",
              "when": {
                "surface-components": "Seeded"
              },
              "rule": "finite"
            },
            {
              "id": "surface-pick-point",
              "label": "在视图拾取位置",
              "type": "button",
              "primary": false,
              "when": {
                "surface-components": "Seeded"
              }
            },
            {
              "id": "surface-minimum",
              "label": "最小封闭部分 / 体素",
              "default": "0",
              "rule": "u64"
            }
          ]
        },
        {
          "title": "表面选区",
          "fields": [
            {
              "id": "surface-region",
              "label": "表面选区 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "不限定 ROI"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ]
            }
          ]
        },
        {
          "title": "当前表面",
          "fields": [
            {
              "id": "surface-visible",
              "label": "显示当前表面",
              "default": true,
              "type": "check"
            },
            {
              "id": "surface-objects",
              "label": "查看连通对象",
              "type": "button",
              "primary": false
            }
          ]
        },
        {
          "title": "导出网格文件",
          "fields": [
            {
              "id": "surface-sample-max",
              "label": "采样数量",
              "default": "128",
              "rule": "integer",
              "min": 1
            },
            {
              "id": "surface-export-path",
              "label": "导出文件",
              "default": "surface.ply"
            },
            {
              "id": "surface-export-matrix",
              "label": "4 × 4 网格变换",
              "default": "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1",
              "type": "matrix"
            },
            {
              "id": "surface-selection-only",
              "label": "仅当前选择",
              "default": true,
              "type": "check"
            },
            {
              "id": "surface-export",
              "label": "导出",
              "type": "button",
              "primary": false
            }
          ],
          "collapsed": true
        }
      ],
      "footer": [
        {
          "id": "surface-error",
          "label": "",
          "default": "",
          "type": "label"
        },
        {
          "id": "surface-run",
          "label": "生成表面",
          "type": "button",
          "primary": true
        }
      ]
    },
    "part": {
      "source": "assets/business.js:189–203; input/handoff/part-fields.md",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "part-tabs",
              "label": "",
              "default": "segment",
              "type": "modes",
              "options": [
                [
                  "segment",
                  "分割"
                ],
                [
                  "edit",
                  "标签编辑"
                ]
              ],
              "columns": 2
            }
          ]
        },
        {
          "title": "分割参数",
          "fields": [
            {
              "id": "part-threshold",
              "label": "分割灰度阈值",
              "default": "0.230647",
              "rule": "finite"
            },
            {
              "id": "part-minimum",
              "label": "最小零件体素数",
              "default": "1",
              "rule": "u64positive"
            }
          ],
          "when": {
            "part-tabs": "segment"
          }
        }
      ],
      "footer": []
    },
    "wall": {
      "source": "assets/business.js:474–546; input/handoff/wall-gap-fields.md",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "wall-tabs",
              "label": "",
              "default": "compute",
              "type": "modes",
              "options": [
                [
                  "compute",
                  "计算"
                ],
                [
                  "evaluate",
                  "评价与显示"
                ]
              ],
              "columns": 2
            }
          ]
        },
        {
          "title": "",
          "fields": [
            {
              "id": "wall-source",
              "label": "灰度数据",
              "default": "600x1800x600.raw",
              "type": "reference",
              "kinds": "data crop-data",
              "bindingKind": "data"
            },
            {
              "id": "wall-label-ref",
              "label": "零件分割结果",
              "default": "分割标签1",
              "type": "reference",
              "kinds": "labels",
              "bindingKind": "labels"
            },
            {
              "id": "wall-material",
              "label": "参与测厚的标签",
              "default": "all",
              "type": "modes",
              "options": [
                [
                  "all",
                  "全部非零标签"
                ],
                [
                  "selected",
                  "指定标签编号"
                ]
              ],
              "columns": 2
            },
            {
              "id": "wall-labels",
              "label": "标签编号",
              "default": "",
              "when": {
                "wall-material": "selected"
              }
            },
            {
              "id": "wall-mesh",
              "label": "测厚表面",
              "default": "表面结果1",
              "type": "reference",
              "kinds": "mesh",
              "bindingKind": "mesh"
            }
          ],
          "when": {
            "wall-tabs": "compute"
          }
        },
        {
          "title": "测厚参数",
          "fields": [
            {
              "id": "wall-threshold",
              "label": "材料灰度阈值（存储值）",
              "default": "0.230647",
              "rule": "finite"
            },
            {
              "id": "wall-distance",
              "label": "最大测量距离 / mm",
              "default": "1",
              "rule": "positive"
            },
            {
              "id": "wall-spacing",
              "label": "采样间距 / mm",
              "default": "0.1",
              "rule": "positive"
            },
            {
              "id": "wall-roi-enabled",
              "label": "限定计算范围",
              "default": false,
              "type": "check"
            },
            {
              "id": "wall-roi",
              "label": "计算范围 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "不限定 ROI"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ],
              "when": {
                "wall-roi-enabled": "true"
              }
            }
          ],
          "when": {
            "wall-tabs": "compute"
          }
        },
        {
          "title": "高级搜索参数",
          "fields": [
            {
              "id": "wall-cone",
              "label": "搜索锥角 / °",
              "default": "30",
              "rule": "finite",
              "min": 0,
              "max": 180
            },
            {
              "id": "wall-directions",
              "label": "搜索方向数",
              "default": "9",
              "type": "combo",
              "options": [
                [
                  "1",
                  "1"
                ],
                [
                  "9",
                  "9"
                ],
                [
                  "17",
                  "17"
                ]
              ]
            },
            {
              "id": "wall-boundary-error",
              "label": "端点边界误差 / mm",
              "default": "0",
              "rule": "nonnegative"
            },
            {
              "id": "wall-boundary-policy",
              "label": "边界支持",
              "default": "complete",
              "type": "combo",
              "options": [
                [
                  "complete",
                  "完整局部支持"
                ],
                [
                  "source",
                  "源范围内局部支持"
                ]
              ]
            }
          ],
          "collapsed": true,
          "when": {
            "wall-tabs": "compute"
          }
        },
        {
          "title": "壁厚结果",
          "fields": [
            {
              "id": "wall-current-result",
              "label": "壁厚结果",
              "default": "壁厚结果1 · 演示",
              "type": "reference",
              "kinds": "analysis",
              "bindingKind": "analysis"
            },
            {
              "id": "wall-locate",
              "label": "定位最薄处",
              "type": "button",
              "primary": false
            },
            {
              "id": "wall-lower",
              "label": "合格厚度下限 / mm",
              "default": "0",
              "rule": "finite"
            },
            {
              "id": "wall-upper",
              "label": "合格厚度上限 / mm",
              "default": "1",
              "rule": "finite"
            }
          ],
          "when": {
            "wall-tabs": "evaluate"
          }
        },
        {
          "title": "统计",
          "fields": [
            {
              "id": "wall-hist-low",
              "label": "直方图下限 / mm",
              "default": "0",
              "rule": "finite"
            },
            {
              "id": "wall-hist-high",
              "label": "直方图上限 / mm",
              "default": "1",
              "rule": "finite"
            },
            {
              "id": "wall-bins",
              "label": "区间数",
              "default": "32",
              "rule": "integer",
              "min": 1
            },
            {
              "id": "wall-min-area",
              "label": "最小区域面积 / mm²",
              "default": "0",
              "rule": "nonnegative"
            }
          ],
          "collapsed": true,
          "when": {
            "wall-tabs": "evaluate"
          }
        }
      ],
      "footer": [
        {
          "id": "wall-error",
          "label": "",
          "default": "",
          "type": "label"
        },
        {
          "id": "wall-run",
          "label": "开始测厚",
          "type": "button",
          "primary": true
        }
      ]
    },
    "gap": {
      "source": "assets/business.js:335–401; input/handoff/wall-gap-fields.md",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "gap-tabs",
              "label": "",
              "default": "detect",
              "type": "modes",
              "options": [
                [
                  "detect",
                  "检测"
                ],
                [
                  "results",
                  "结果与统计"
                ]
              ],
              "columns": 2
            }
          ]
        },
        {
          "title": "输入",
          "fields": [
            {
              "id": "gap-source",
              "label": "灰度数据",
              "default": "600x1800x600.raw",
              "type": "reference",
              "kinds": "data crop-data",
              "bindingKind": "data"
            },
            {
              "id": "gap-use-detection-region",
              "label": "按 ROI 筛选孔隙",
              "default": false,
              "type": "check"
            },
            {
              "id": "gap-detection-roi",
              "label": "孔隙筛选 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "不限定 ROI"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ],
              "when": {
                "gap-use-detection-region": "true"
              }
            }
          ],
          "when": {
            "gap-tabs": "detect"
          }
        },
        {
          "title": "检测阈值",
          "fields": [
            {
              "id": "gap-ratio",
              "label": "阈值比例",
              "default": "",
              "rule": "finite"
            },
            {
              "id": "gap-absolute",
              "label": "阈值绝对值（存储值）",
              "default": "",
              "rule": "finite"
            },
            {
              "id": "gap-background",
              "label": "背景灰度均值",
              "default": "",
              "rule": "finite"
            },
            {
              "id": "gap-material",
              "label": "材料灰度均值",
              "default": "",
              "rule": "finite"
            }
          ],
          "id": "gap-threshold-group",
          "when": {
            "gap-tabs": "detect"
          }
        },
        {
          "title": "孔隙结果",
          "fields": [
            {
              "id": "gap-read-result",
              "label": "孔隙结果",
              "default": "孔隙结果1 · 演示",
              "type": "reference",
              "kinds": "analysis",
              "bindingKind": "analysis"
            },
            {
              "id": "gap-defect",
              "label": "孔隙编号",
              "default": "1",
              "rule": "integer",
              "min": 1
            },
            {
              "id": "gap-locate",
              "label": "定位切片",
              "type": "button",
              "primary": false
            },
            {
              "id": "gap-select",
              "label": "选择",
              "type": "button",
              "primary": false
            },
            {
              "id": "gap-isolate",
              "label": "隔离",
              "type": "button",
              "primary": false
            }
          ],
          "when": {
            "gap-tabs": "results"
          }
        },
        {
          "title": "统计范围",
          "fields": [
            {
              "id": "gap-scope",
              "label": "",
              "default": "all",
              "type": "modes",
              "options": [
                [
                  "all",
                  "全部检测范围"
                ],
                [
                  "roi",
                  "指定 ROI"
                ]
              ],
              "columns": 2
            },
            {
              "id": "gap-evaluation-roi",
              "label": "统计范围 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "不限定 ROI"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ],
              "when": {
                "gap-scope": "roi"
              }
            },
            {
              "id": "gap-policy",
              "label": "统计口径",
              "default": "whole",
              "type": "combo",
              "options": [
                [
                  "whole",
                  "相交则整个孔隙"
                ],
                [
                  "intersection",
                  "仅计算 ROI 内交集"
                ]
              ]
            },
            {
              "id": "gap-filter",
              "label": "按最小体积过滤",
              "default": false,
              "type": "check"
            },
            {
              "id": "gap-minimum",
              "label": "最小体积 / mm³",
              "default": "0",
              "rule": "nonnegative",
              "when": {
                "gap-filter": "true"
              }
            }
          ],
          "when": {
            "gap-tabs": "results"
          }
        }
      ],
      "footer": [
        {
          "id": "gap-error",
          "label": "",
          "default": "",
          "type": "label"
        },
        {
          "id": "gap-start",
          "label": "开始检测",
          "type": "button",
          "primary": true
        }
      ]
    },
    "alignment": {
      "source": "assets/measurement.js:16–40 (runtime); input/handoff/ui-sdk-trace.md",
      "groups": [
        {
          "title": "",
          "fields": [
            {
              "id": "alignment-tabs",
              "label": "测量任务",
              "default": "align",
              "type": "modes",
              "options": [
                [
                  "align",
                  "参考与对齐"
                ],
                [
                  "inspect",
                  "尺寸 / 几何"
                ],
                [
                  "deviation",
                  "表面偏差"
                ],
                [
                  "volume",
                  "体素体积"
                ]
              ],
              "columns": 2
            }
          ]
        },
        {
          "title": "输入",
          "fields": [
            {
              "id": "m-file-choose",
              "label": "打开参考文件…",
              "type": "button",
              "primary": false
            },
            {
              "id": "align-source",
              "label": "被测表面",
              "default": "表面结果1",
              "type": "reference",
              "kinds": "mesh",
              "bindingKind": "mesh"
            },
            {
              "id": "align-target",
              "label": "参考表面",
              "default": "参考表面1",
              "type": "reference",
              "kinds": "mesh",
              "bindingKind": "mesh"
            },
            {
              "id": "m-file-unit",
              "label": "文件长度单位",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "请选择"
                ],
                [
                  "ModelUnit",
                  "模型单位（无物理单位）"
                ],
                [
                  "Millimeter",
                  "毫米"
                ],
                [
                  "Meter",
                  "米"
                ]
              ]
            },
            {
              "id": "m-file-coordinate",
              "label": "文件与被测输入的坐标关系",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "请选择"
                ],
                [
                  "same",
                  "坐标轴与方向一致"
                ],
                [
                  "initial",
                  "由粗初姿态给定刚体关系"
                ]
              ]
            }
          ],
          "when": {
            "alignment-tabs": "align"
          }
        },
        {
          "title": "对齐方法",
          "fields": [
            {
              "id": "align-method",
              "label": "",
              "default": "SequentialPlanes",
              "type": "modes",
              "options": [
                [
                  "SequentialPlanes",
                  "顺序平面基准"
                ],
                [
                  "PlaneTwoHoles",
                  "平面与双孔"
                ],
                [
                  "Rps",
                  "参考点约束（RPS）"
                ],
                [
                  "ConstrainedBestFit",
                  "带基准的最佳拟合"
                ]
              ],
              "columns": 1
            },
            {
              "id": "align-datum-a",
              "label": "第一基准平面",
              "default": "",
              "type": "reference",
              "kinds": "roi",
              "bindingKind": ""
            },
            {
              "id": "align-datum-b",
              "label": "第二基准平面",
              "default": "",
              "type": "reference",
              "kinds": "roi",
              "bindingKind": ""
            },
            {
              "id": "align-datum-c",
              "label": "第三基准平面",
              "default": "",
              "type": "reference",
              "kinds": "roi",
              "bindingKind": ""
            }
          ],
          "when": {
            "alignment-tabs": "align"
          }
        },
        {
          "title": "初始变换矩阵",
          "fields": [
            {
              "id": "m-initial",
              "label": "4 × 4 刚体矩阵",
              "default": "1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1",
              "type": "matrix"
            }
          ],
          "collapsed": true,
          "when": {
            "alignment-tabs": "align"
          }
        },
        {
          "title": "被测几何",
          "fields": [
            {
              "id": "inspect-result",
              "label": "对齐结果",
              "default": "",
              "type": "reference",
              "kinds": "analysis",
              "bindingKind": ""
            },
            {
              "id": "geometryTask",
              "label": "",
              "default": "geometry",
              "type": "modes",
              "options": [
                [
                  "geometry",
                  "单几何"
                ],
                [
                  "section",
                  "圆截面"
                ],
                [
                  "pair",
                  "双几何"
                ]
              ]
            },
            {
              "id": "inspect-kind",
              "label": "几何类型",
              "default": "圆",
              "type": "combo",
              "options": [
                [
                  "点",
                  "点"
                ],
                [
                  "直线",
                  "直线"
                ],
                [
                  "平面",
                  "平面"
                ],
                [
                  "圆",
                  "圆"
                ],
                [
                  "球",
                  "球"
                ],
                [
                  "圆柱",
                  "圆柱"
                ]
              ]
            },
            {
              "id": "m-inspect-direction",
              "label": "方向",
              "default": [
                "0",
                "0",
                "1"
              ],
              "type": "vector",
              "rule": "finite"
            },
            {
              "id": "m-inspect-use-roi",
              "label": "限定几何取样范围",
              "default": false,
              "type": "check"
            },
            {
              "id": "inspect-roi",
              "label": "几何取样 ROI",
              "default": "",
              "type": "combo",
              "options": [
                [
                  "",
                  "不限定 ROI"
                ],
                [
                  "demo-box",
                  "ROI盒1"
                ],
                [
                  "demo-sphere",
                  "ROI球1"
                ]
              ],
              "when": {
                "m-inspect-use-roi": "true"
              }
            },
            {
              "id": "inspect-metric",
              "label": "测量项",
              "default": "半径",
              "type": "combo",
              "options": [
                [
                  "半径",
                  "半径"
                ],
                [
                  "直径",
                  "直径"
                ],
                [
                  "中心 X",
                  "中心 X"
                ],
                [
                  "中心 Y",
                  "中心 Y"
                ],
                [
                  "中心 Z",
                  "中心 Z"
                ],
                [
                  "拟合 RMS",
                  "拟合 RMS"
                ],
                [
                  "最大拟合残差",
                  "最大拟合残差"
                ]
              ]
            },
            {
              "id": "m-inspect-nominal",
              "label": "与名义值比较",
              "default": false,
              "type": "check"
            },
            {
              "id": "inspect-nominal",
              "label": "名义值",
              "default": "",
              "rule": "finite",
              "when": {
                "m-inspect-nominal": "true"
              }
            },
            {
              "id": "m-section-point",
              "label": "截面平面点",
              "default": [
                "0",
                "0",
                "0"
              ],
              "type": "vector",
              "rule": "finite",
              "when": {
                "geometryTask": "section"
              }
            },
            {
              "id": "m-section-normal",
              "label": "截面法向",
              "default": [
                "0",
                "0",
                "1"
              ],
              "type": "vector",
              "rule": "finite",
              "when": {
                "geometryTask": "section"
              }
            },
            {
              "id": "m-section-spacing",
              "label": "采样间距",
              "default": "0.1",
              "rule": "positive",
              "when": {
                "geometryTask": "section"
              }
            },
            {
              "id": "m-section-tolerance",
              "label": "平面容差",
              "default": "1e-8",
              "rule": "positive",
              "when": {
                "geometryTask": "section"
              }
            },
            {
              "id": "inspect-kind-b",
              "label": "几何 B 类型",
              "default": "Plane",
              "type": "combo",
              "options": [
                [
                  "Point",
                  "点"
                ],
                [
                  "Line",
                  "直线"
                ],
                [
                  "Plane",
                  "平面"
                ],
                [
                  "Circle",
                  "圆"
                ],
                [
                  "Sphere",
                  "球"
                ],
                [
                  "Cylinder",
                  "圆柱"
                ]
              ],
              "when": {
                "geometryTask": "pair"
              }
            },
            {
              "id": "m-direction-b",
              "label": "B 方向",
              "default": [
                "0",
                "0",
                "1"
              ],
              "type": "vector",
              "rule": "finite",
              "when": {
                "geometryTask": "pair"
              }
            },
            {
              "id": "inspect-tolerance-low",
              "label": "允许偏差下限",
              "default": "",
              "rule": "finite",
              "when": {
                "m-inspect-nominal": "true"
              }
            },
            {
              "id": "inspect-tolerance-high",
              "label": "允许偏差上限",
              "default": "",
              "rule": "finite",
              "when": {
                "m-inspect-nominal": "true"
              }
            }
          ],
          "when": {
            "alignment-tabs": "inspect"
          }
        },
        {
          "title": "表面偏差",
          "fields": [
            {
              "id": "deviation-result",
              "label": "对齐结果",
              "default": "",
              "type": "reference",
              "kinds": "analysis",
              "bindingKind": ""
            },
            {
              "id": "deviation-metric",
              "label": "距离方式",
              "default": "UnsignedDistance",
              "type": "combo",
              "options": [
                [
                  "UnsignedDistance",
                  "表面距离"
                ],
                [
                  "NominalNormalProjection",
                  "名义面法向投影"
                ]
              ]
            },
            {
              "id": "deviation-distance",
              "label": "最大匹配距离 / mm",
              "default": "1",
              "rule": "positive"
            },
            {
              "id": "deviation-reverse",
              "label": "检查参考面反向覆盖",
              "default": true,
              "type": "check"
            },
            {
              "id": "m-use-normal",
              "label": "限定法向夹角",
              "default": false,
              "type": "check"
            },
            {
              "id": "m-normal-cosine",
              "label": "最小法向余弦",
              "default": "0.5",
              "rule": "finite",
              "min": -1,
              "max": 1,
              "when": {
                "m-use-normal": "true"
              }
            }
          ],
          "when": {
            "alignment-tabs": "deviation"
          }
        },
        {
          "title": "体素体积",
          "fields": [
            {
              "id": "m-volume-method",
              "label": "体积统计方式",
              "default": "StoredValueRange",
              "type": "combo",
              "options": [
                [
                  "StoredValueRange",
                  "存储值范围"
                ],
                [
                  "Labels",
                  "标签编号"
                ]
              ]
            },
            {
              "id": "volume-source",
              "label": "灰度体",
              "default": "600x1800x600.raw",
              "type": "reference",
              "kinds": "data labels",
              "bindingKind": "data"
            },
            {
              "id": "volume-min",
              "label": "灰度下限（存储值）",
              "default": "0",
              "rule": "finite"
            },
            {
              "id": "volume-max",
              "label": "灰度上限（存储值）",
              "default": "1",
              "rule": "finite"
            },
            {
              "id": "m-volume-label-ids",
              "label": "标签编号（逗号分隔）",
              "default": "",
              "when": {
                "m-volume-method": "Labels"
              }
            },
            {
              "id": "volume-enclosed",
              "label": "要求选区非空且不接触范围边界",
              "default": false,
              "type": "check"
            }
          ],
          "when": {
            "alignment-tabs": "volume"
          }
        }
      ],
      "footer": [
        {
          "id": "alignment-run",
          "label": "开始对齐",
          "type": "button",
          "primary": true
        }
      ]
    },
    "results": {
      "source": "assets/revision.js report workspace; assets/measurement.js:22–24; input/preview/index.html:87,92",
      "groups": [
        {
          "title": "报告",
          "fields": [
            {
              "id": "report-name",
              "label": "名称",
              "default": "工作台演示报告"
            },
            {
              "id": "report-template",
              "label": "模板",
              "default": "标准检测报告",
              "type": "combo",
              "options": [
                [
                  "标准检测报告",
                  "标准检测报告"
                ],
                [
                  "壁厚报告",
                  "壁厚报告"
                ],
                [
                  "孔隙报告",
                  "孔隙报告"
                ]
              ]
            },
            {
              "id": "report-include-view",
              "label": "包含当前视图",
              "default": true,
              "type": "check"
            },
            {
              "id": "report-include-parameters",
              "label": "包含参数",
              "default": true,
              "type": "check"
            },
            {
              "id": "report-include-results",
              "label": "包含结果",
              "default": true,
              "type": "check"
            }
          ]
        },
        {
          "title": "当前结果",
          "fields": [
            {
              "id": "report-summary",
              "label": "",
              "default": "内建演示报告",
              "type": "label"
            },
            {
              "id": "right-show-results",
              "label": "查看明细",
              "type": "button",
              "primary": false
            }
          ]
        },
        {
          "title": "对齐方案文件",
          "fields": [
            {
              "id": "align-export",
              "label": "导出方案",
              "type": "button",
              "primary": false
            },
            {
              "id": "align-restore",
              "label": "载入方案",
              "type": "button",
              "primary": false
            }
          ],
          "collapsed": true
        }
      ],
      "footer": [
        {
          "id": "report-open",
          "label": "打开报告",
          "type": "button",
          "primary": true
        }
      ]
    }
  }
})LAYOUTJSON";
}
}
