#pragma once
#include "features.h"
namespace cad {
std::string referenceKey(const Feature& feature);
Shape readReferenceCache(Kernel&,const std::string&,std::vector<FaceLookPtr>&);
void writeReferenceCache(Kernel&,const std::string&,const Shape&,const std::vector<FaceLookPtr>&);
}
