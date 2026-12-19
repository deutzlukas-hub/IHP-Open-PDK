/* $Id: c_osdi.cc 2026/05/02 $ -*- C++ -*-
 * Copyright (C) 2007 Albert Davis
 * 2026 Lukas Deutz
 * 2024-2026 Felix Salfelder
 * Author: Lukas Deutz <DeutzLukas@protonmail.com>
 *
 * This file is part of "Gnucap", the Gnu Circuit Analysis Package
 *
 * This file is distributed as is, completely without warranty or
 * service support. The author and its employees are not liable for
 * the condition or performance of the software.
 *
 * The author owns the copyright but shall not be liable for any
 * infringement of copyright or other proprietary rights brought by
 * third parties against the users of the software.
 *
 * The author hereby disclaims all implied warranties.
 *
 * This author grants the users the right to modify, copy, and
 * redistribute this file, for any purpose, both within the user's
 * organization and externally.
 */
// code style comment:  Use of "reinterpret_cast" is always bad style.
/*--------------------------------------------------------------------------*/
#include <io_trace.h>
#include <io_.h>
#include <io_dir.h>
#include <md.h>
#include <u_limit.h>
#include <e_cardlist.h>
#include <e_storag.h>
#include <e_hsparam.h>
#include <e_paramlist.h>
#include <e_node.h>
#include <c_comand.h>
#include <d_dot.h>
#include <globals.h>
#include <m_random.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <vector>
#include "osdi_0_5.h"
#include "osdi_oomr.h"
/*--------------------------------------------------------------------------*/
#if !defined(UNCONNECTED_NODES)
  #define UNCONNECTED_NODES uDISALLOW
#endif
/*--------------------------------------------------------------------------*/
#define chk_matrix_consistency() \
    for (uint32_t ii = 0; ii < desc->num_jacobian_entries; ++ii){ \
      OsdiJacobianEntry& entry = desc->jacobian_entries[ii]; \
      OsdiNodePair pair = entry.nodes; \
      uint32_t const i_row = pair.node_1; \
      uint32_t const i_col = pair.node_2; \
      uint32_t const j_row = node_mapping[i_row]; \
      uint32_t const j_col = node_mapping[i_col]; \
      uint32_t const ground_index = matrix_nodes(); \
      if (j_row == ground_index || j_col == ground_index){ \
      }else{ \
        assert(j_row < static_cast<uint32_t>(matrix_nodes())); \
        assert(j_col < static_cast<uint32_t>(matrix_nodes())); \
        assert(_matrix(j_row, j_col).first == _matrix(j_row, j_col).first); \
      } \
      if (j_row == ground_index || j_col == ground_index){ \
      }else if (entry.react_ptr_off != INVALID_NODE_) { \
        assert(_matrix(j_row, j_col).second == _matrix(j_row, j_col).second); \
      }else{ \
      } \
    }
/*--------------------------------------------------------------------------*/
enum {uGROUND=1, uFLOAT=2, uDISALLOW=3};
/*--------------------------------------------------------------------------*/
namespace {
/*--------------------------------------------------------------------------*/
const uint32_t INVALID_NODE_ = UINT32_MAX;
const uint32_t GROUND_NODE_ = UINT32_MAX;
const uint32_t AC_FLAGS = ANALYSIS_AC | CALC_OP | CALC_RESIST_JACOBIAN | CALC_REACT_JACOBIAN;
const uint32_t DC_FLAGS = ANALYSIS_DC | ANALYSIS_STATIC | CALC_OP | ENABLE_LIM |
                          CALC_RESIST_JACOBIAN | CALC_RESIST_RESIDUAL | CALC_RESIST_LIM_RHS;
const uint32_t TRAN_FLAGS = ANALYSIS_TRAN | CALC_OP | ENABLE_LIM |
                            CALC_RESIST_JACOBIAN | CALC_RESIST_RESIDUAL | CALC_RESIST_LIM_RHS |
                            CALC_REACT_JACOBIAN | CALC_REACT_RESIDUAL | CALC_REACT_LIM_RHS;
/*--------------------------------------------------------------------------*/
// OpenVAF's optional setup-only extension (osdi_random.h).
constexpr uint32_t OSDI_RANDOM_MODE_INSTANCE = 1;
struct OsdiRandomTable {
  double (*uniform)(int32_t seed, double start, double end, uint32_t mode);
  double (*normal)(int32_t seed, double mean, double deviation, uint32_t mode);
  double (*exponential)(int32_t seed, double mean, uint32_t mode);
  double (*poisson)(int32_t seed, double mean, uint32_t mode);
  double (*chi_square)(int32_t seed, double degrees, uint32_t mode);
  double (*student_t)(int32_t seed, double degrees, uint32_t mode);
  double (*erlang)(int32_t seed, double stages, double mean, uint32_t mode);
};
/*--------------------------------------------------------------------------*/
class OSDI_RANDOM_SCOPE;
thread_local OSDI_RANDOM_SCOPE* osdi_random_scope = nullptr;

class OSDI_RANDOM_SCOPE {
  OSDI_RANDOM_SCOPE* const _previous;
public:
  CARD const* const instance;
  int32_t const trial{OPT::rndseed};
  bool sampled{false};

  explicit OSDI_RANDOM_SCOPE(CARD const* instance)
    : _previous(osdi_random_scope), instance(instance)
  {
    osdi_random_scope = this;
  }
  ~OSDI_RANDOM_SCOPE() { osdi_random_scope = _previous; }
};
/*--------------------------------------------------------------------------*/
extern "C" double osdi_rdist_normal(int32_t seed, double mean, double deviation,
                                    uint32_t mode) noexcept
{
  assert(osdi_random_scope);
  osdi_random_scope->sampled = true;
  uint32_t const trial = static_cast<uint32_t>(osdi_random_scope->trial);
  uint32_t sample_seed = static_cast<uint32_t>(seed) + trial;
  if (mode == OSDI_RANDOM_MODE_INSTANCE && osdi_random_scope->instance) {
    // Hash the hierarchical instance name and the two seeds so repeated
    // setup in a trial gives the same draw, independent of setup order.
    constexpr uint64_t fnv_prime = 1099511628211ULL;
    uint64_t key = 14695981039346656037ULL;
    for (auto* card = osdi_random_scope->instance; card; card = card->owner()) {
      for (unsigned char ch : card->short_label()) {
        key = (key ^ ch) * fnv_prime;
      }
      key *= fnv_prime; // Separate labels with a zero byte.
    }
    key ^= (static_cast<uint64_t>(static_cast<uint32_t>(seed)) << 32) | trial;
    // Mix adjacent seeds before narrowing to the Gnucap generator's state.
    key = (key ^ (key >> 30)) * 0xbf58476d1ce4e5b9ULL;
    key = (key ^ (key >> 27)) * 0x94d049bb133111ebULL;
    sample_seed = static_cast<uint32_t>(key ^ (key >> 31));
  }
  int32_t state = static_cast<int32_t>(sample_seed);
  return rdist::normal(state, mean, deviation);
}
/*--------------------------------------------------------------------------*/
// String Wrapper class to access proteced _data member
// Used to push string params into OSDI, while Gnucap retains ownership
class String_Access : public String {
  public:
    static const char* data(String const& Value) noexcept
    {
      char* String::* member = &String_Access::_data;
      return Value.*member;
    }
};
/*--------------------------------------------------------------------------*/
class SIM_PARAS {
  static const char* _names[];
  static const char* _names_str[];
  double _vals[8]{};
  const char* _vals_str[6]{};
  public:
  OsdiSimParas as_osdi_sim_paras(); // BUG: inherit?
  int compare(const SIM_PARAS& p) const;
  void update_vals();
  void update_vals_str();
};
/*--------------------------------------------------------------------------*/
// BUG: unneeded
OsdiSimParas SIM_PARAS::as_osdi_sim_paras()
{
  return { //
    const_cast<char**>(_names),
    _vals,
    const_cast<char**>(_names_str),
    const_cast<char**>(_vals_str)
  };
}
/*--------------------------------------------------------------------------*/
int SIM_PARAS::compare(const SIM_PARAS& p) const
{
  for (auto i = std::begin(_vals), j = std::begin(p._vals); i != std::end(_vals); ++i, ++j) {
    if (*i != *j) { untested();
      return *i < *j ? -1 : 1;
    }else{
    }
  }
  // BUG: compare string simulation parameter values once supported
  // incomplete();
  return 0;
}
/*--------------------------------------------------------------------------*/
// Verilog-AMS 2023 LRM, section 9.15, Table 9-27
const char* SIM_PARAS::_names[] = { //
  "iniLim",
  "gmin",
  "tnom",
  "scale",
  "reltol",
  "vntol",
  "abstol",
  "chgtol",
  nullptr
};
/*--------------------------------------------------------------------------*/
// Verilog-AMS 2023 LRM, section 9.15, Table 9-28
const char* SIM_PARAS::_names_str[] = { //
  "analysis_name",
  "analysis_type",
  "cwd",
  "module",
  "instance",
  "path",
  nullptr
};
/*--------------------------------------------------------------------------*/
void SIM_PARAS::update_vals()
{
  // TODO: only update if OPT has changed
  _vals[0] = 0.;
  _vals[1] = OPT::gmin;
  _vals[2] = OPT::tnom_c;
  _vals[3] = OPT::scale;
  _vals[4] = OPT::reltol;
  _vals[5] = OPT::vntol;
  _vals[6] = OPT::abstol;
  _vals[7] = OPT::chgtol;
}
/*--------------------------------------------------------------------------*/
void SIM_PARAS::update_vals_str()
{
  // TODO: populate string simulation parameters.
  // incomplete();
  _vals_str[0] = nullptr;
  _vals_str[1] = nullptr;
  _vals_str[2] = nullptr;
  _vals_str[3] = nullptr;
  _vals_str[4] = nullptr;
  _vals_str[5] = nullptr;
}
/*--------------------------------------------------------------------------*/
SIM_PARAS sim_paras;
/*--------------------------------------------------------------------------*/
struct UNION_FIND {
private:
  uint32_t* _node_mapping;
  uint32_t _n;

  uint32_t find(uint32_t x) {
    if (x == INVALID_NODE_ || _node_mapping[x] == x){
      return x;
    }else{
      _node_mapping[x] = find(_node_mapping[x]);
      return _node_mapping[x];
    }
  }
public:
  UNION_FIND(uint32_t* Node_mapping, uint32_t n):
    _node_mapping(Node_mapping),
    _n(n)
  {
    for (uint32_t i = 0; i < _n; ++i)
      _node_mapping[i] = i;
  }

  void unite(uint32_t a, uint32_t b)
  {
    assert(a != INVALID_NODE_); // OSDI allows invalid only for b

    a = find(a);
    b = find(b);

    // If either set is grounded, ground the other set
    if (a == INVALID_NODE_ || b == INVALID_NODE_){
      if (a != INVALID_NODE_){
        _node_mapping[a] = INVALID_NODE_;
      }else{ untested();
      }
      if (b != INVALID_NODE_){ untested();
        _node_mapping[b] = INVALID_NODE_;
      }else{
      }
      return;
    }else{
    }

    // The smaller index becomes the root
    if (a < b) {
      _node_mapping[b] = a;
    }else if (b < a) {
      _node_mapping[a] = b;
    }else{ untested();
    }
  }

  int compactify() {
    int num_unique_nodes = 0;

    for (uint32_t i = 0; i < _n; ++i){
      if (_node_mapping[i] == GROUND_NODE_){
        // belongs to a class that is collapsed to ground, do nothing
      }else if (_node_mapping[i] == i){
        // root. assign next compact index
        _node_mapping[i] = num_unique_nodes;
        ++num_unique_nodes;
      }else{
        // assign parent's compact index
        assert(_node_mapping[i] < i);
        _node_mapping[i] = _node_mapping[_node_mapping[i]];
      }
    }
    return num_unique_nodes;
  }
};
/*--------------------------------------------------------------------------*/
// TODO: make sparse?
class MATRIX {
  int _m;
  DPAIR* _data;
private:
  MATRIX(const MATRIX&) = delete;
  MATRIX& operator=(const MATRIX&) = delete;
public:
  MATRIX() : _m(0), _data(nullptr) {}
  explicit MATRIX(int m) : _m(m), _data(nullptr) { allocate(m); }
  ~MATRIX() { delete[] _data; }
  int size() const { untested(); return _m; }
  DPAIR* data() { return _data; }
  const DPAIR* data() const { untested(); return _data; }

  void allocate(int m) {
    if (m == _m) {
    }else{
      delete[] _data;
      _data = nullptr;
      _m = m;
      if(m){
	_data = new DPAIR[m * m];
      }else{ untested();
      }
    }
    clear();
  }

  DPAIR& operator()(int i, int j) { return at(i,j); }
  const DPAIR& operator()(int i, int j) const { untested();
    assert(i >= 0 && i < _m);
    assert(j >= 0 && j < _m);
    return _data[i * _m + j];
  }

  void zero() { fill(DPAIR(0., 0.)); }
  void zero_first() { fill(0.); }

  void iwant(int i, int j) { at(i,j) = DPAIR(0., 0.);}
  bool is_allocated(int i, int j) const{
    return at(i,j) == at(i,j);
  }

private:
  DPAIR& at(int i, int j) {
    assert(i >= 0 && i < _m);
    assert(j >= 0 && j < _m);
    return _data[i * _m + j];
  }
  DPAIR const& at(int i, int j)const { return const_cast<MATRIX*>(this)->at(i,j); }

  void fill(const DPAIR& value) {
    if (_data) {
      std::fill_n(_data, _m * _m, value);
    }else{ untested();
    }
  }
  void clear(){
    double nan = std::numeric_limits<double>::quiet_NaN();
    for(int i = 0; i < _m; ++i ){
      for(int j = 0; j < _m; ++j ){
	if(at(i, j) == at(i, j)){
	  at(i,j) = DPAIR(nan, nan);
	}
      }
    }
  }
  void fill(double const& value) {
    if (_data) {
      for(int i = 0; i< _m * _m; ++i){
	_data[i].first = value;
      }
    }else{
    }
  }
};
/*--------------------------------------------------------------------------*/
// Adopt Gnucap limiters to the OSDI callback interface
double osdi_pnjlim(bool init, bool* changed, double vnew, double vold, double vt, double vcrit)
{
  // BUG Gnucap's pnj_limit() does not clamp large negative steps as ngspice's DEVpnjlim()
  double const result = init ? vcrit : pnj_limit(vnew, vold, vt, vcrit);
  *changed = init || result != vnew;
  return result;
}
/*--------------------------------------------------------------------------*/
double osdi_fetlim(bool init, bool* changed, double vnew, double vold, double vto)
{ untested();
  double const result = init ? vto + 0.1 : fet_limit_vgs(vnew, vold, vto);
  *changed = init || result != vnew;
  return result;
}
/*--------------------------------------------------------------------------*/
double osdi_vdslim(bool init, bool* changed, double vnew, double vold)
{ untested();
  double const result = init ? 0.1 : fet_limit_vds(vnew, vold);
  *changed = init || result != vnew;
  return result;
}
/*--------------------------------------------------------------------------*/
// Add limitlog stub called by VBIC model
// Reference: ngspice DEVlimitlog() in
// https://github.com/imr/ngspice/blob/master/src/spicelib/devices/devsup.c
double osdi_limitlog(bool, bool* changed, double delta_temp_new, double, double)
{
  incomplete();
  assert(!std::isnan(delta_temp_new));
  *changed = false;
  return delta_temp_new;
}
/*--------------------------------------------------------------------------*/
const struct {
  const char* name;
  uint32_t num_args;
  void* func_ptr;
} gnucap_limit_functions[] = { //
  {"pnjlim", 2, (void*)osdi_pnjlim},
  {"fetlim", 1, (void*)osdi_fetlim},
  {"vdslim", 0, (void*)osdi_vdslim},
  {"limvds", 0, (void*)osdi_vdslim},
  {"limitlog", 1, (void*)osdi_limitlog}
};
/*--------------------------------------------------------------------------*/
struct OOMR_CONTEXT {
  const CARD* provider{};
  std::string member;
  uint32_t type{};
  uint32_t export_id{};
  bool compiled{};
  bool failed{};
  // Initialized consumers may retain a string across supplier reinitialization.
  std::set<std::string> strings;

  const void* exported_value() const;
  const Base* native_value() const {
    auto* scope = provider->subckt();
    if (!scope) {
      return nullptr;
    }
    auto* params = scope->params();
    return params->deep_lookup(member).e_val(nullptr, params);
  }
};
using OOMR_BINDINGS = std::vector<OOMR_CONTEXT>;
/*--------------------------------------------------------------------------*/
class COMMON_OSDI : public COMMON_PARAMLIST {
private:
  //--------------------------------------------------------------------
  // osdi abi
  void* const _osdi_handle;
  OsdiDescriptor* const _osdi_descriptor;
  // OSDI model storage populated during setup_model()
  void* _osdi_model{nullptr};
  bool _model_initialized{false}; // BUG
  int32_t _model_setup_trial{0};
  SIM_PARAS _sim_paras;
  // Populated by setup_model()
  // Contains a list of errors that occurred while checking the model parameters
  // and any execution flags emitted by the behavioral Verilog-A code
  mutable OsdiInitInfo _osdi_init_info{};
  //--------------------------------------------------------------------
  // Shared body for precalc_first / precalc_last.
  void precalc(const PARAM_LIST* scope);
  //--------------------------------------------------------------------
  // Out of module references
  std::shared_ptr<OOMR_BINDINGS> _oomr_bindings;
public:
  // Lookups are shared across copies.
  // TODO: Release the lookup tables when the library is unloaded.
  std::map<std::string, int>* const _opvar_lookup{nullptr};
  std::map<std::string, int>* const _param_lookup{nullptr};
  struct OOMR_ENTRY { uint32_t index, type; };
  using OOMR_LOOKUP = std::map<std::string, OOMR_ENTRY>;
  std::shared_ptr<OOMR_LOOKUP> _oomr_import_lookup{std::make_shared<OOMR_LOOKUP>()};
  std::shared_ptr<OOMR_LOOKUP> _oomr_export_lookup{std::make_shared<OOMR_LOOKUP>()};
  //--------------------------------------------------------------------
  COMMON_OSDI(void* Handle, OsdiDescriptor* Desc);
  COMMON_OSDI(const COMMON_OSDI& p);
  COMMON_COMPONENT* clone() const override;
  ~COMMON_OSDI();
  //--------------------------------------------------------------------
  int compare(const COMMON& other) const override;
  bool has_less() const override {return true;}
  //--------------------------------------------------------------------
  // setups
  void setup_parameter();
  void setup_model();
  bool has_oomr_imports() const {return !_oomr_import_lookup->empty();}
  //--------------------------------------------------------------------
  // OSDI handle accessors (could make handles public)
  void* osdi_handle() const {return _osdi_handle;}
  const OsdiDescriptor* osdi_descriptor() const {return _osdi_descriptor;}
  void* osdi_model() const {return _osdi_model;}; // BUG. void*
  OsdiInitInfo osdi_init_info() const {return _osdi_init_info;}
  //--------------------------------------------------------------------
  // Set param
  int set_param_by_name(std::string Name, std::string Value) override;
  // void set_param_by_index(int i, std::string& Value, int Offset) override;
  //--------------------------------------------------------------------
  // Precalc
  void precalc_first(const PARAM_LIST* scope) override;
  void precalc_last(const PARAM_LIST* scope) override;
  void push_params_into_osdi_model() const;
  void push_params_into_osdi_instance(void *osdi_instance) const;
  void push_param_into_osdi_instance(void *osdi_instance, int idx, Base const *Value) const;
  void push_param_into_osdi_model(int idx, Base const* Value) const;
  void bind_oomrs(std::shared_ptr<OOMR_BINDINGS> bindings);
  void check_oomr_reads() const;
  //--------------------------------------------------------------------
  // other stuff
  std::string name() const override { untested();return osdi_descriptor()->name;}
};
/*--------------------------------------------------------------------------*/
COMMON_OSDI::COMMON_OSDI(void* Handle, OsdiDescriptor* Desc)
  : COMMON_PARAMLIST(CC_STATIC),
    _osdi_handle(Handle),
    _osdi_descriptor(Desc),
    _opvar_lookup(new std::map<std::string, int>),
    _param_lookup(new std::map<std::string, int>)
{
  assert(_osdi_descriptor);
  assert(_osdi_handle);
  setup_parameter();
  _osdi_model = std::calloc(1, _osdi_descriptor->model_size);
  assert(_osdi_model);
}
/*--------------------------------------------------------------------------*/
COMMON_OSDI::COMMON_OSDI(const COMMON_OSDI& p)
  : COMMON_PARAMLIST(p),
    _osdi_handle(p._osdi_handle),
    _osdi_descriptor(p._osdi_descriptor),
    _sim_paras(p._sim_paras),
    _opvar_lookup(p._opvar_lookup),
    _param_lookup(p._param_lookup),
    _oomr_import_lookup(p._oomr_import_lookup),
    _oomr_export_lookup(p._oomr_export_lookup)
{
  trace3("COMMON_OSDI copy", &p, this, p._osdi_model);
  assert(_osdi_descriptor);
  assert(_osdi_handle);

  _osdi_model = std::calloc(1, _osdi_descriptor->model_size);
  assert(_osdi_model);
}
/*--------------------------------------------------------------------------*/
COMMON_COMPONENT* COMMON_OSDI::clone() const
{
  auto copy = std::make_unique<COMMON_OSDI>(*this);
  if (_model_initialized) {
    copy->bind_oomrs(_oomr_bindings);
    copy->push_params_into_osdi_model();
    copy->setup_model();
  }
  return copy.release();
}
/*--------------------------------------------------------------------------*/
COMMON_OSDI::~COMMON_OSDI()
{
  std::free(_osdi_model);
}
/*--------------------------------------------------------------------------*/
int COMMON_OSDI::compare(const COMMON& other) const
{
  int c;
  if (this == &other) {
    return 0;
  }else if ((c = COMMON_PARAMLIST::compare(other))){
    return c;
  }else{
  }

  auto const* other_osdi = prechecked_cast<COMMON_OSDI const*>(&other);
  assert(other_osdi);

  if (intptr_t d = _osdi_descriptor - other_osdi->_osdi_descriptor) { untested();
    return d<0?-1:1;
  }else if ((c = COMMON_PARAMLIST::compare(other))) { untested();
    return c;
  }else if (_oomr_bindings != other_osdi->_oomr_bindings) {
    return _oomr_bindings < other_osdi->_oomr_bindings ? -1 : 1;
  }else if (_model_initialized != other_osdi->_model_initialized) {
    // BUG. initialisation state does not belong here.
    return _model_initialized ? 1 : -1;
  }else if (_model_setup_trial != other_osdi->_model_setup_trial) {
    return _model_setup_trial < other_osdi->_model_setup_trial ? -1 : 1;
  }else if(_model_initialized) {
   return _sim_paras.compare(other_osdi->_sim_paras);
  }else{
    return 0;
  }
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::setup_parameter()
{
  for (uint32_t i = 0; i < _osdi_descriptor->num_params; ++i){
    // Populate _params
    OsdiParamOpvar& p = _osdi_descriptor->param_opvar[i];
    assert((p.flags & PARA_KIND_MASK) == PARA_KIND_INST || (p.flags & PARA_KIND_MASK) == PARA_KIND_MODEL);

    if (std::strcmp(p.name[0], "$mfactor") == 0) {
      continue;
    }

    switch (p.flags & PARA_TY_MASK){
      case PARA_TY_REAL: {
        PARAM_INSTANCE param{};
        param = PARAMETER<double>();
        _params.set(p.name[0], param);
        break;
      }
      case PARA_TY_INT: {
        PARAM_INSTANCE param{};
        param = PARAMETER<int>();
        _params.set(p.name[0], param);
        break;
      }
      case PARA_TY_STR: {
        PARAM_INSTANCE param{};
        param = PARAMETER<vString>();
        _params.set(p.name[0], param);
        break;
      }
      default: untested(); incomplete(); // TODO:
    }
    // Populate _param_lookup
    for (uint32_t j = 0; j <= p.num_alias; ++j) {
      (*_param_lookup)[p.name[j]] = i;
    }
  }
  // Populate opvar_lookup
  for (uint32_t i = _osdi_descriptor->num_params; i <  _osdi_descriptor->num_params + _osdi_descriptor->num_opvars; ++i){
    OsdiParamOpvar& p = _osdi_descriptor->param_opvar[i];
    assert((p.flags & PARA_KIND_MASK) == static_cast<uint32_t>(PARA_KIND_OPVAR));

    for (uint32_t j = 0; j <= p.num_alias; ++j){
      (*_opvar_lookup)[p.name[j]] = i;
    }
  }

  auto discover = reinterpret_cast<decltype(&osdi_oomr)>(dlsym(_osdi_handle, "osdi_oomr"));
  const auto* table = discover ? discover(_osdi_descriptor) : nullptr;
  if (!table) {
    return;
  }
  auto populate = [&](OOMR_LOOKUP& lookup, const OsdiOomrParam* entries, uint32_t count, bool qualified) {
    if (count && (!entries || !_osdi_descriptor->access)) {
      throw Exception(name() + ": incomplete OOMR descriptor");
    }
    for (uint32_t i = 0; i < count; ++i) {
      const auto& ref = entries[i];
      const std::string path(ref.name ? ref.name : "");
      auto dot = path.find('.');
      bool valid = qualified ? dot != std::string::npos && dot > 0 && dot + 1 < path.size()
                              && dot == path.rfind('.') : !path.empty() && dot == std::string::npos;
      const bool scalar = ref.type == PARA_TY_REAL || ref.type == PARA_TY_INT || ref.type == PARA_TY_STR;
      if (!valid || !scalar || !lookup.emplace(path, OOMR_ENTRY{i, ref.type}).second) {
        throw Exception(name() + ": invalid OSDI reference '" + path + "'");
      }
    }
  };
  populate(*_oomr_import_lookup, table->refs, table->num_refs, true);
  populate(*_oomr_export_lookup, table->exports, table->num_exports, false);
}
/*--------------------------------------------------------------------------*/
const CARD* find_oomr_provider(const CARD& consumer, const std::string& name)
{
  for (const CARD* card = &consumer; card; card = card->owner()) {
    try {
      const CARD* provider = card->find_in_my_scope(name);
      if (!provider->makes_own_scope()) {
        return provider;
      }
    }catch (const Exception_Cant_Find&) {
    }
  }
  return nullptr;
}
/*--------------------------------------------------------------------------*/
const COMMON_OSDI* osdi_provider(const CARD* card)
{
  auto* component = dynamic_cast<const COMPONENT*>(card);
  return component ? dynamic_cast<const COMMON_OSDI*>(component->common()) : nullptr;
}
/*--------------------------------------------------------------------------*/
const void* OOMR_CONTEXT::exported_value() const
{
  // The provider may have replaced its model during precalculation.
  auto* c = osdi_provider(provider);
  return c ? c->osdi_descriptor()->access(nullptr, c->osdi_model(), export_id,
                                          ACCESS_FLAG_OOMR_EXPORT) : nullptr;
}
/*--------------------------------------------------------------------------*/
double osdi_oomr_get_real(void* context) noexcept
{
  auto& ref = *static_cast<OOMR_CONTEXT*>(context);
  try {
    double value = NOT_VALID;
    if (ref.compiled) {
      if (auto* p = static_cast<const double*>(ref.exported_value())) {
        value = *p;
      }
    }else{
      value = ref.provider->localparam_value(ref.member);
    }
    if (value != NOT_VALID && std::isfinite(value)) {
      return value;
    }
  }catch (...) {
    // Report after returning across the C ABI.
  }
  ref.failed = true;
  return 0.;
}
/*--------------------------------------------------------------------------*/
int32_t osdi_oomr_get_integer(void* context) noexcept
{
  auto& ref = *static_cast<OOMR_CONTEXT*>(context);
  try {
    if (ref.compiled) {
      if (auto* p = static_cast<const int32_t*>(ref.exported_value())) {
        return *p;
      }
    }else if (auto* value = dynamic_cast<const Integer*>(ref.native_value())) {
      if (!value->is_NA()) {
        return value->value();
      }
    }
  }catch (...) {
    // Report after returning across the C ABI.
  }
  ref.failed = true;
  return 0;
}
/*--------------------------------------------------------------------------*/
const char* osdi_oomr_get_string(void* context) noexcept
{
  auto& ref = *static_cast<OOMR_CONTEXT*>(context);
  try {
    const char* text = nullptr;
    if (ref.compiled) {
      if (auto* p = static_cast<const char* const*>(ref.exported_value())) {
        text = *p;
      }
    }else if (auto* value = dynamic_cast<const String*>(ref.native_value())) {
      if (!value->is_NA()) {
        text = String_Access::data(*value);
      }
    }
    if (text) {
      return ref.strings.emplace(text).first->c_str();
    }
  }catch (...) {
    // Report after returning across the C ABI.
  }
  ref.failed = true;
  return "";
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::bind_oomrs(std::shared_ptr<OOMR_BINDINGS> bindings)
{
  _oomr_bindings = std::move(bindings);
  if (!_oomr_bindings) {
    return;
  }
  for (uint32_t i = 0; i < _oomr_bindings->size(); ++i) {
    auto& ref = (*_oomr_bindings)[i];
    if (!ref.provider) {
      continue;
    }
    auto* slot = static_cast<OsdiOomrBinding*>(_osdi_descriptor->access(
        nullptr, _osdi_model, i, ACCESS_FLAG_OOMR | ACCESS_FLAG_BIND));
    if (!slot) {
      throw Exception(name() + ": cannot bind " + ref.member);
    }
    ref.failed = false;
    slot->context = &ref;
    switch (ref.type) {
    case PARA_TY_REAL: slot->get_real = osdi_oomr_get_real; break;
    case PARA_TY_INT: slot->get_integer = osdi_oomr_get_integer; break;
    case PARA_TY_STR: slot->get_string = osdi_oomr_get_string; break;
    default: throw Exception(name() + ": unsupported OOMR type");
    }
  }
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::setup_model()
{
  trace1("COMMON_OSDI::setup_model", this);
  _model_initialized = false;
  // Clear before setup
  _osdi_init_info = {};
  OsdiSimParas inputs = _sim_paras.as_osdi_sim_paras();

  OSDI_RANDOM_SCOPE random_scope(nullptr);
  _osdi_descriptor->setup_model(
    _osdi_handle,
    _osdi_model,
    &inputs,
    &_osdi_init_info
    );
  check_oomr_reads();
  // Bound corner values can change between trials even without an OSDI random callback.
  _model_setup_trial = (random_scope.sampled || _oomr_bindings) ? random_scope.trial : 0;
  _model_initialized = true;
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::check_oomr_reads() const
{
  if (_oomr_bindings) {
    for (const auto& ref : *_oomr_bindings) {
      if (ref.failed) {
        throw Exception(name() + ": cannot read OSDI reference " +
                        ref.provider->long_label() + "." + ref.member);
      }
    }
  }
}
/*--------------------------------------------------------------------------*/
int COMMON_OSDI::set_param_by_name(std::string Name, std::string Value) {
  trace2("COMMON_OSDI::set_param_by_name", Name.c_str(), Value.c_str());
  // catch hs parameters and forward to COMMON_COMPONENT
  if (!Name.empty() && Name[0] == '$') {
    // BUG: stray return.
    return COMMON_COMPONENT::set_param_by_name(Name, Value);
  }else{
  }

  const auto it = _param_lookup->find(Name);

  if (it == _param_lookup->end()) {
    throw Exception_No_Match(Name);
  }

  const char* name = _osdi_descriptor->param_opvar[it->second].name[0];
  return _params.set(name, Value); // BUG _params.set() performs another lookup
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::push_param_into_osdi_model(int idx, Base const* Value) const
{
  assert(idx >= 0);
  idx = _param_lookup->at(_params.name(idx));
  assert(static_cast<uint32_t>(idx) < _osdi_descriptor->num_params);
  assert(Value);

  OsdiParamOpvar& p = _osdi_descriptor->param_opvar[idx];
  assert((p.flags & PARA_KIND_MASK) == PARA_KIND_MODEL);

  void* ptr = _osdi_descriptor->access(nullptr, _osdi_model, idx, ACCESS_FLAG_SET);
  assert(ptr);

  switch (p.flags & PARA_TY_MASK){
    case PARA_TY_REAL: {
      Float const* f = prechecked_cast<Float const*>(Value);
      assert(f);
      if (!f->is_NA()){
        const double val = f->value();
        *static_cast<double*>(ptr) = val;
        trace3("OSDI set MODEL REAL", p.name[0], val, val == *static_cast<double*>(ptr));
      }else{ untested();
      }
      break;
    }

    case PARA_TY_INT: {
      Integer const* i = prechecked_cast<Integer const*>(Value);
      assert(i);
      if (!i->is_NA()){
        const int32_t val = i->value();
        *static_cast<int*>(ptr) = val;
        trace3("OSDI set MODEL INT", p.name[0], val, val == *static_cast<int*>(ptr));
      }else{ untested();
      }
      break;
    }

    case PARA_TY_STR: {
      String const* s = prechecked_cast<String const*>(Value);
      assert(s);
      if (!s->is_NA()){
        const char* val = String_Access::data(*s);
        *static_cast<char**>(ptr) = const_cast<char*>(val);
        trace3("OSDI set MODEL STR", p.name[0], val, val == *static_cast<char**>(ptr));
      }
      break;
    }
    default: untested();
      throw Exception("Unsupported OSDI parameter type");
  }
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::push_param_into_osdi_instance(void* osdi_instance, int idx, Base const* Value) const {

  assert(idx >= 0);
  idx = _param_lookup->at(_params.name(idx));
  assert(static_cast<uint32_t>(idx) < _osdi_descriptor->num_params);
  assert(Value);

  OsdiParamOpvar& p = _osdi_descriptor->param_opvar[idx];
  assert((p.flags & PARA_KIND_MASK) == PARA_KIND_INST);

  void* ptr = _osdi_descriptor->access(osdi_instance, _osdi_model, idx, ACCESS_FLAG_SET | ACCESS_FLAG_INSTANCE);
  assert(ptr);

  switch (p.flags & PARA_TY_MASK){
    case PARA_TY_REAL: {
      Float const* f = prechecked_cast<Float const*>(Value);
      assert(f);
      if (!f->is_NA()){
        const double val = f->value();
        *static_cast<double*>(ptr) = val;
        trace3("OSDI set INST REAL", p.name[0], val, val == *static_cast<double*>(ptr));
      }else{ untested();
      }
      break;
    }

    case PARA_TY_INT: {
      Integer const* i = prechecked_cast<Integer const*>(Value);
      assert(i);
      if (!i->is_NA()){
        const int32_t val = i->value();
        *static_cast<int*>(ptr) = val;
        trace3("OSDI set INST INT", p.name[0], val, val == *static_cast<int*>(ptr));
      }else{ untested();
      }
      break;
    }

    case PARA_TY_STR: { untested();
      String const* s = prechecked_cast<String const*>(Value);
      assert(s);
      if (!s->is_NA()){ untested();
        const char* val = String_Access::data(*s);
        *static_cast<char**>(ptr) = const_cast<char*>(val);
        trace3("OSDI set INST STR", p.name[0], val, val == *static_cast<char**>(ptr));
      }
      break;
    }

    default: untested();
      throw Exception("Unsupported OSDI parameter type");
  }
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::push_params_into_osdi_model() const
{

  for (int i = 0; i < _params.size(); ++i){
    int idx = _param_lookup->at(_params.name(i));
    const auto& p = _osdi_descriptor->param_opvar[idx];
    if ((p.flags & PARA_KIND_MASK) == PARA_KIND_MODEL
        && _params[i].has_hard_value()) {
      Base const* value = _params[i].value();
      push_param_into_osdi_model(i, value);
    }else{
    }
  }
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::push_params_into_osdi_instance(void* osdi_instance) const
{
  assert(osdi_instance);

  for (int i = 0; i < _params.size(); ++i){
    int idx = _param_lookup->at(_params.name(i));
    const auto& p = _osdi_descriptor->param_opvar[idx];
    if ((p.flags & PARA_KIND_MASK) == PARA_KIND_INST
        && _params[i].has_hard_value()) {
      Base const* value = _params[i].value();
      push_param_into_osdi_instance(osdi_instance, i, value);
    }else{
    }
  }
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::precalc(const PARAM_LIST* scope)
{
  assert(scope);
  sim_paras.update_vals();
  sim_paras.update_vals_str();
  _sim_paras = sim_paras;
  for (int i = 0; i < _params.size(); ++i){
    if (_params[i].has_hard_value()) {
      _params[i].e_val(nullptr, scope);
    }else{
    }
  }
  if (!has_oomr_imports()) {
    push_params_into_osdi_model();
    setup_model();
  }
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::precalc_first(const PARAM_LIST* scope)
{
  trace1("COMMON_OSDI::precalc_first", this);
  precalc(scope);
}
/*--------------------------------------------------------------------------*/
void COMMON_OSDI::precalc_last(const PARAM_LIST* scope)
{
  trace1("COMMON_OSDI::precalc_last", this);
  precalc(scope);
}
/*--------------------------------------------------------------------------*/
static double trash;
/*--------------------------------------------------------------------------*/
class DEV_OSDI : public STORAGE {
  std::shared_ptr<OOMR_BINDINGS> _oomr_bindings;
  // OSDI storage for device instance
  void* _osdi_instance{nullptr};
  // Data structure that is populated during setup_instance() with list of
  // errors that occurred while checking the model parameters and any execution
  // flags emitted by the behavioral Verilog-A code
  OsdiInitInfo _osdi_init_info{};
  // Data structure to store simulator options, analysis_mode, local device
  // state and rhs vector pointers
  OsdiSimInfo _osdi_sim_info{};
  //--------------------------------------------------------------------
  // Nodes
  node_t* _nodes{nullptr};
  int _int_nodes{0}; // number of internal nodes after collapse, why?
  int _matrix_nodes{-1}; // number external plus internal nodes after collapse
  std::vector<bool> _voltage_nodes; // compact indices of electrical potentials
  //--------------------------------------------------------------------
  // Internal device states
  int _num_states{0};
  double* _states_0{nullptr}; // OSDI next_state
  double* _states_1{nullptr}; // OSDI prev_state
  //--------------------------------------------------------------------
  // Local Jacobian and rhs
  MATRIX _matrix;
  // Local residuals
  int _num_rhs{0};
  double* _i0{nullptr}; // RHS resistive: current iteration
  double* _i1{nullptr}; // RHS resistive: previous iteration
  double* _q[OPT::_keep_time_steps]{}; // reactive history
  double* _dqdt[OPT::_keep_time_steps]{}; // derivative history
  double* _v1{nullptr}; // previous solution during DC; op during AC

  std::vector<int> _jacobian_mask; // marks Jacobian entries written by OSDI
  bool _sim_info_ready{false};
  //--------------------------------------------------------------------
  //void push_into_osdi_instance(int idx, Base const *Value);
  void setup_instance();
  void setup_sim_info();
  void update_sim_info();
  //--------------------------------------------------------------------
  // Accessors for data structures stored in _osdi_instance
  uint32_t* osdi_node_mapping() const;
  uint32_t* osdi_state_indices() const;
  bool* osdi_collapsed() const;
  double** osdi_jacobian_ptr_resist() const;
  double** osdi_jacobian_ptr_react(const OsdiJacobianEntry& entry) const;
  //--------------------------------------------------------------------
  METHOD effective_method() const;
  void differentiate();
  double comp_alpha();
  double dqdt(int i, METHOD method) const;
  COMPLEX noise_transfer_at_node(uint32_t osdi_node) const;
public:
  //--------------------------------------------------------------------
  DEV_OSDI() = default;
  DEV_OSDI(const DEV_OSDI &p);
  ~DEV_OSDI();
  //--------------------------------------------------------------------
  std::string dev_type()const override {
    auto c = prechecked_cast<COMMON_OSDI const*>(common());
    assert(c);
    return c->osdi_descriptor()->name; // why not modelname?
  }
  //--------------------------------------------------------------------
  void attach_osdi_common(COMMON_OSDI* c);
  //--------------------------------------------------------------------
protected:
  // Override virtual methods from STORAGE
  //--------------------------------------------------------------------
  CARD* clone() const override {return new DEV_OSDI(*this);}
  //--------------------------------------------------------------------
  // precalc
  void precalc_first() override;
  void precalc_last() override;
  void precalc(bool last);
  int is_valid() const override;
  void expand() override;
  void expand_last() override;
  //--------------------------------------------------------------------
  // irrelevant spice stuff
  bool print_type_in_spice() const override {untested(); return true;}
  char id_letter() const override {untested(); return 'N';}
  //--------------------------------------------------------------------
  // nodes and ports
  std::string port_name(int i) const override;
  node_t& n_(int i) const override {return _nodes[i];}
  int max_nodes() const override;
  int min_nodes() const override {return 0;}
  int ext_nodes() const override {return max_nodes();}
  int int_nodes() const override {return _int_nodes;}
  int net_nodes() const override {return _net_nodes;}
  int matrix_nodes() const override {return _matrix_nodes;}
  int rhs_size() const;

  // void map_nodes() override; // STORAGE
  //--------------------------------------------------------------------
  // DC and Trans analysis
  double tr_probe_num(const std::string& x) const override;
  double tr_amps() const override { untested(); return NOT_VALID; }
  void tr_begin() override;
  void tr_iwant_matrix() override;
  bool tr_needs_eval() const override;
  bool do_tr() override;
  void tr_load() override;
  TIME_PAIR tr_review() override;
  double tr_involts() const override { untested(); unreachable(); return NOT_VALID;}
  double tr_involts_limited() const override { untested(); incomplete(); return NOT_VALID;}
  void tr_advance() override;
  void tr_regress() override;
  //--------------------------------------------------------------------
  // AC analysis
  void ac_begin() override;
  void ac_iwant_matrix() override;
  void do_ac() override;
  void ac_load() override;
  double noise_num(const std::string& name) const override;
  COMPLEX ac_involts() const override {untested(); incomplete(); return COMPLEX(0., 0.);}
};
/*--------------------------------------------------------------------------*/
DEV_OSDI::DEV_OSDI(const DEV_OSDI& p)
  : STORAGE(p),
    _num_states(p._num_states)
{
  auto c = prechecked_cast<COMMON_OSDI const*>(p.common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  _osdi_instance = std::calloc(1, desc->instance_size);
  assert(_osdi_instance);
  // preserve topology
  _nodes = new node_t[desc->num_nodes];
  for (uint32_t i = 0; i < desc->num_nodes; ++i){
    _nodes[i] = p._nodes[i];
  }
}
/*--------------------------------------------------------------------------*/
DEV_OSDI::~DEV_OSDI()
{
  std::free(_osdi_instance);

  delete[] _nodes;
  delete[] _v1;
  delete[] _i0;
  delete[] _i1;

  for (int k = 0; k < OPT::_keep_time_steps; ++k) {
    delete[] _q[k];
    delete[] _dqdt[k];
  }
  delete[] _states_0;
  delete[] _states_1;
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::attach_osdi_common(COMMON_OSDI* c) {
  assert(c);
  assert(!_osdi_instance);

  STORAGE::attach_common(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  _osdi_instance = std::calloc(1, desc->instance_size);
  assert(_osdi_instance);

  _nodes = new node_t[desc->num_nodes];

  _num_states = desc->num_states;
}
/*--------------------------------------------------------------------------*/
int DEV_OSDI::max_nodes() const
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  return c->osdi_descriptor()->num_terminals;
}
/*--------------------------------------------------------------------------*/
int DEV_OSDI::rhs_size() const
{
  return _num_rhs;
}
/*--------------------------------------------------------------------------*/
std::string DEV_OSDI::port_name(int i) const
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  if(desc->nodes && i >= 0 &&
    static_cast<uint32_t>(i) < desc->num_terminals &&
    desc->nodes[i].name) {
    return desc->nodes[i].name;
    }else{ untested();
    }
  return "";
}
/*--------------------------------------------------------------------------*/
uint32_t* DEV_OSDI::osdi_node_mapping() const
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  return (uint32_t*)((char*)_osdi_instance + c->osdi_descriptor()->node_mapping_offset);
}
/*--------------------------------------------------------------------------*/
uint32_t* DEV_OSDI::osdi_state_indices() const
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  return (uint32_t*)((char*)_osdi_instance + c->osdi_descriptor()->state_idx_off);
}
/*--------------------------------------------------------------------------*/
bool* DEV_OSDI::osdi_collapsed() const
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  return (bool*)((char*)_osdi_instance + c->osdi_descriptor()->collapsed_offset);
}
/*--------------------------------------------------------------------------*/
double** DEV_OSDI::osdi_jacobian_ptr_resist() const
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  return (double**)((char*)_osdi_instance + c->osdi_descriptor()->jacobian_ptr_resist_offset);
}
/*--------------------------------------------------------------------------*/
double** DEV_OSDI::osdi_jacobian_ptr_react(const OsdiJacobianEntry& entry) const
{
  assert(entry.react_ptr_off != INVALID_NODE_);
  return (double**)((char*)_osdi_instance + entry.react_ptr_off);
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::expand_last()
{
  auto* c = prechecked_cast<const COMMON_OSDI*>(common());
  _oomr_bindings = std::make_shared<OOMR_BINDINGS>(c->_oomr_import_lookup->size());
  for (const auto& entry : *c->_oomr_import_lookup) {
    auto& ref = (*_oomr_bindings)[entry.second.index];
    ref.type = entry.second.type;
    const auto dot = entry.first.find('.');
    ref.provider = find_oomr_provider(*this, entry.first.substr(0, dot));
    if (!ref.provider) {
      continue;
    }
    ref.member = entry.first.substr(dot + 1);
    if (auto* supplier = osdi_provider(ref.provider)) {
      auto it = supplier->_oomr_export_lookup->find(ref.member);
      if (it != supplier->_oomr_export_lookup->end() && it->second.type == ref.type) {
        ref.compiled = true;
        ref.export_id = it->second.index;
        continue;
      }
    }else if (auto* scope = ref.provider->subckt()) {
      const auto* value = scope->params()->deep_lookup(ref.member).value();
      if ((ref.type == PARA_TY_REAL && dynamic_cast<const Float*>(value)) ||
          (ref.type == PARA_TY_INT && dynamic_cast<const Integer*>(value)) ||
          (ref.type == PARA_TY_STR && dynamic_cast<const String*>(value))) {
        continue;
      }
    }
    const char* type = ref.type == PARA_TY_REAL ? "real" : ref.type == PARA_TY_INT ? "integer" : "string";
    throw Exception(long_label() + ": cannot resolve OSDI reference '" + entry.first +
                    "' as a " + type + " localparam of " + ref.provider->long_label());
  }
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::precalc(bool last)
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);

  if (c->has_oomr_imports()) {
    // Use compiled defaults for node collapse before expansion.
    auto model = std::make_unique<COMMON_OSDI>(*c);
    model->bind_oomrs(last ? _oomr_bindings : nullptr);
    model->push_params_into_osdi_model();
    model->setup_model();
    attach_common(model.release());
    c = prechecked_cast<COMMON_OSDI const*>(common());
  }
  c->push_params_into_osdi_instance(_osdi_instance);

  double const temperature = hsparam()->temp_k(scope()->params());
  trace1("OSDI temperature", temperature);

  const OsdiDescriptor* const desc = c->osdi_descriptor();
  _osdi_init_info = {}; // Clear before setup
  OsdiSimParas inputs = sim_paras.as_osdi_sim_paras();

  OSDI_RANDOM_SCOPE random_scope(this);
  desc->setup_instance(
    c->osdi_handle(),
    _osdi_instance,
    c->osdi_model(),
    temperature,
    net_nodes(),
     &inputs,
     &_osdi_init_info);
  c->check_oomr_reads();
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::precalc_first()
{
  STORAGE::precalc_first();
  precalc(false);
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::precalc_last()
{
  STORAGE::precalc_last();
  precalc(true);

  if (!is_valid()) { untested();
    throw Exception(long_label() + ": invalid OSDI parameters");
  }else{
  }

  if (!_sim_info_ready){
    setup_sim_info();
  }else{
  }
}
/*--------------------------------------------------------------------------*/
int DEV_OSDI::is_valid() const
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  OsdiInitInfo const model_info = c->osdi_init_info();
  if(_osdi_init_info.num_errors) {
    return 0;
  }else if(model_info.num_errors) {
    return 0;
  }else if ((_osdi_init_info.flags | model_info.flags) & EVAL_RET_FLAG_FATAL) {
    return 0;
  }else{
  // incomplete(); how valid?
    return 1;
  }
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::expand()
{
  trace1("DEV_OSDI::expand()", this);
  STORAGE::expand();

  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  if (c->has_oomr_imports()) {
    q_expand_last();
  }
  // collapse nodes
  uint32_t* node_mapping = osdi_node_mapping();
  assert(node_mapping);

  UNION_FIND union_find(node_mapping, desc->num_nodes);

  if (desc->num_collapsible > 0){
    const bool* collapse = osdi_collapsed();
    assert(collapse);

    for (uint32_t ii = 0; ii < desc->num_collapsible; ++ii){
      if (collapse[ii]) {
        OsdiNodePair pair = desc->collapsible[ii];
        union_find.unite(pair.node_1, pair.node_2);
      }
      else{
      }
    }
  }
  // Map each OSDI node to a compact local index
  // [0..desc->num_nodes) => [0.._num_unique_nodes)
  _matrix_nodes = union_find.compactify();
  assert(matrix_nodes() >= 0);
  assert(matrix_nodes() <= int(desc->num_nodes));
  for(int i = 0; i < int(desc->num_nodes); ++i){
    assert(int(node_mapping[i]) < matrix_nodes());
  }
  _int_nodes = matrix_nodes() - ext_nodes(); // why?
  assert(_int_nodes>=0);

  //-------- Map grounded nodes to local scratch index
  uint32_t const ground_index = matrix_nodes();
  bool has_ground = false;
  _voltage_nodes.assign(matrix_nodes(), false);
  for (uint32_t i = 0; i < desc->num_nodes; ++i){
    if (node_mapping[i] == INVALID_NODE_){
      node_mapping[i] = ground_index;
      has_ground = true;
    }else{
      assert(node_mapping[i] < static_cast<uint32_t>(matrix_nodes()));
      const auto& node = desc->nodes[i];
      if (!node.is_flow && node.units && std::strcmp(node.units, "V") == 0) {
        _voltage_nodes[node_mapping[i]] = true;
      }
    }
  }

  // Add one rhs entry if at least one node has been collapsed to ground
  _num_rhs = matrix_nodes() + has_ground;

  //-------- Setup unconnected external ports
  for (int ii = 0; ii < ext_nodes(); ++ii){
    // TODO: collapsing of external nodes is unsupported
    assert(node_mapping[ii] == static_cast<uint32_t>(ii));
    if (ii >= net_nodes()){
      // Omitted trailing ports become private nodes
      n_(ii).clear();
      n_(ii).new_model_node(
      '.' + long_label() + ".floating_" + std::to_string(ii),
        this);
    }else{
      // Allocate omitted leading or intermediate ports
      // Ground, and already allocated ports are left unchanged
      if (!n_(ii).is_connected()){
        // BUG: assumes ports are electrical
        // TODO: Resolve declared discipline via OsdiNatureRef.ref_type/index and OSDI_DISCIPLINES
        NODE* electrical = node_dispatcher["electrical"];
        assert(electrical);
        n_(ii).set_type(electrical);
      }else{
      }
      n_(ii).set_used();
      n_(ii).allocate(3);
    }
  }
  //-------- Set up internal nodes
  for (int i = ext_nodes(); i < matrix_nodes(); ++i){
    _nodes[i].new_model_node(
      '.' + long_label() + ".internal_" + std::to_string(i),
      this);
  }

  //-------- Allocate evaluation state
  if (desc->num_states > 0) {
    // Each device has its own state buffers, so state indices map directly to
    // buffer slot
    uint32_t* state_indices = osdi_state_indices();
    for (uint32_t i = 0; i < desc->num_states; ++i) {
      state_indices[i] = i;
    }
    assert(!_states_0);
    assert(!_states_1);
    _states_0 = new double[_num_states]();
    _states_1 = new double[_num_states]();
  }else{
  }

  //--------  Allocate Joacbian and RHS, and solution vectors for unique nodes
  assert(!_matrix.data());
  assert(!_i0);
  assert(!_i1);
  assert(!_v1);
  for (int k = 0; k < OPT::_keep_time_steps; ++k) {
    assert(!_dqdt[k]);
  }

  _matrix.allocate(matrix_nodes());

  _v1 = new double[rhs_size()]();
  _i0 = new double[rhs_size()];
  _i1 = new double[rhs_size()];
  for (int k = 0; k < OPT::_keep_time_steps; ++k) {
    _q[k] = new double[rhs_size()]();
    _dqdt[k] = new double[matrix_nodes()];
  }

  //-------- Set up OSDI jacobian pointers to local device matrix
  _jacobian_mask.assign(matrix_nodes() * matrix_nodes(), 0);

  if (desc->num_jacobian_entries > 0) {
    double **jacobian_ptr_resist = osdi_jacobian_ptr_resist();
    assert(jacobian_ptr_resist);

    for (uint32_t ii = 0; ii < desc->num_jacobian_entries; ++ii){
      OsdiJacobianEntry& entry = desc->jacobian_entries[ii];
      OsdiNodePair pair = entry.nodes;

      uint32_t const i_row = pair.node_1;
      uint32_t const i_col = pair.node_2;

      // map to local device index
      uint32_t const j_row = node_mapping[i_row];
      uint32_t const j_col = node_mapping[i_col];

      // Jacobians that involve grounded nodes write into trash
      if (j_row == ground_index || j_col == ground_index){
        jacobian_ptr_resist[ii] = &trash;
      }else{
        assert(j_row < static_cast<uint32_t>(matrix_nodes()));
        assert(j_col < static_cast<uint32_t>(matrix_nodes()));
        jacobian_ptr_resist[ii] = &_matrix(j_row, j_col).first;
        _jacobian_mask[j_row * matrix_nodes() + j_col] = 1;
	_matrix.iwant(j_row, j_col);
      }
      if (entry.react_ptr_off != INVALID_NODE_) {
        double** react_ptr = osdi_jacobian_ptr_react(entry);
        if (j_row == ground_index || j_col == ground_index) {
          *react_ptr = &trash;
        }else{
	  assert(_jacobian_mask[j_row * matrix_nodes() + j_col]);
          *react_ptr = &_matrix(j_row, j_col).second;
        }
      }else{
      }
    }
  }else{ untested();
  }
  //-------- Debugging
  for (int ii = 0; ii < max_nodes(); ++ii) {
    assert(_nodes[ii].is_connected()); // external nodes
  }
  for (int ii = max_nodes(); ii < matrix_nodes(); ++ii) {
    assert(_nodes[ii].is_connected());  // internal nodes
  }
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::setup_sim_info()
{
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  _osdi_sim_info.paras = sim_paras.as_osdi_sim_paras();
  _osdi_sim_info.prev_solve = _v1;

  if (desc->num_states) {
    assert(_states_1);
    assert(_states_0);
    _osdi_sim_info.prev_state = _states_1;
    _osdi_sim_info.next_state = _states_0;
  }else{
    _osdi_sim_info.prev_state = nullptr;
    _osdi_sim_info.next_state = nullptr;
  }
  _sim_info_ready = true;
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::update_sim_info()
{
  _osdi_sim_info.abstime = _sim->_time0;
  _osdi_sim_info.dt = _dt;
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::tr_begin()
{
  trace1("DEV_OSDI::tr_begin()", this);
  // assert(matrix_nodes() > 0);
  STORAGE::tr_begin();
  update_sim_info();

  // Zero-initialize all:
  _matrix.zero();

  std::fill_n(_v1, rhs_size(), 0.);
  std::fill_n(_i0, rhs_size(), 0.);
  std::fill_n(_i1, rhs_size(), 0.);
  for (int k = 0; k < OPT::_keep_time_steps; ++k) {
    std::fill_n(_q[k], rhs_size(), 0.);
    std::fill_n(_dqdt[k], matrix_nodes(), 0.);
  }

  if (_num_states){
    assert(_states_0);
    assert(_states_1);
    std::fill_n(_states_0, _num_states, 0.);
    std::fill_n(_states_1, _num_states, 0.);
  }else{
  }
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::tr_iwant_matrix()
{
  for (int i = 0; i < matrix_nodes(); ++i){
    for (int j = 0; j < matrix_nodes(); ++j){
      if(_matrix.is_allocated(i, j)){
	_sim->_aa.iwant(n_(i).m_(), n_(j).m_());
      }else{
      }
    }
  }
}
/*--------------------------------------------------------------------------*/
bool DEV_OSDI::tr_needs_eval() const
{
  if (_sim->_time0 != _time[0]) { untested();
    return false;
  }else if (has_probes()) {
    return true;
  }else if (!OPT::lcbypass){ untested();
    return true;
  }else if (!converged()){
    return true;
  }else if (_sim->is_advance_or_first_iteration()) {
    return true;
  }else if (_sim->uic_now()) { untested();
    return false;
  }else{
    // Pairwise-difference checks are deferred; comparisons between unkowns
    // require type checks (voltage, current)
    // NB: DEV_SPICE uses zero absolute tolerance for its solution bypass checks
    for (int i = 0; i < matrix_nodes(); ++i) {
      if (!conchk(_v1[i], n_(i).v0(), OPT::abstol,
		  OPT::reltol * OPT::bypasstol)) {
	return true;
      }else{
      }
    }
    return false;
  }
}
/*--------------------------------------------------------------------------*/
METHOD DEV_OSDI::effective_method() const
{
  if (_time[1] == _time[2] || _dt < _sim->_dtmin * 1.01) {
    return mEULER;
  }else{
  }

  switch (_method_a) {
    case mTRAPEULER: untested();
      return mEULER;
    case mTRAPGEAR: untested();
      return mGEAR;
    case mEULER:
    case mTRAP:
    case mGEAR:
      return _method_a;
  }
  unreachable();
  throw Exception(long_label() + ": unsupported integration method");
}

/*--------------------------------------------------------------------------*/
double DEV_OSDI::comp_alpha()
{
  assert(_sim->analysis_is_tran_dynamic() || _sim->analysis_is_tran_restore());
  assert(_dt > 0.);

  switch (effective_method()) {
    case mEULER:
      return 1.0 / _dt;
    case mTRAP:
      return 2.0 / _dt;
    case mGEAR:
      return 1.5 / _dt;
    // effective_method() currently maps hybrid methods to non-hybrid methods.
    // These cases are unreachable and listed only to avoid compiler warnings.
    case mTRAPGEAR:
    case mTRAPEULER:
      break;
  }
  unreachable();
  throw Exception(long_label() + ": unsupported integration method");
}

/*--------------------------------------------------------------------------*/
// BUG? somehow this duplicates STORAGE.
// STORAGE is a base class..
double DEV_OSDI::dqdt(int i, METHOD method) const
{
  switch (method) {
    case mEULER:
      return (_q[0][i] - _q[1][i]) / _dt;

    case mTRAP:
      assert(OPT::_keep_time_steps >= 2);
      return 2.0 * (_q[0][i] - _q[1][i]) / _dt - _dqdt[1][i];

    case mGEAR:
      assert(OPT::_keep_time_steps >= 3);
      return (3./2.) * (_q[0][i] - _q[1][i]) / _dt
        - (1./2.) * (_q[1][i] - _q[2][i])
        / (_time[1] - _time[2]);
    // effective_method() currently maps hybrid methods to non-hybrid methods.
    // These cases are unreachable and listed only to avoid compiler warnings.
    case mTRAPGEAR:
    case mTRAPEULER:
      break;
  }
  unreachable();
  throw Exception("unsupported integration method");
}

/*--------------------------------------------------------------------------*/
void DEV_OSDI::differentiate()
{
  trace1("DEV_OSDI::differentiate", static_cast<int>(_method_a));

  assert(_sim->analysis_is_tran_dynamic() || _sim->analysis_is_tran_restore());

  const METHOD method = effective_method();
  assert(_dt > 0.);
  assert(matrix_nodes() >= 0);

  for (int i = 0; i < matrix_nodes(); ++i) {
    _dqdt[0][i] = dqdt(i, method);
    _i0[i] -= _dqdt[0][i];
  }
}
/*--------------------------------------------------------------------------*/
bool DEV_OSDI::do_tr()
{
  trace2("DEV_OSDI::do_tr()", _time[0], _sim->iteration_number());
  assert(_osdi_instance);

  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  if (_sim->analysis_is_dcop()) {
    _osdi_sim_info.flags = DC_FLAGS;
    _osdi_sim_info.dt = 0.;
  }else if (_sim->analysis_is_tran()) {
    _osdi_sim_info.flags = TRAN_FLAGS;
    if (_sim->analysis_is_tran_static()) {
      _osdi_sim_info.flags |= ANALYSIS_STATIC | ANALYSIS_IC;
      _osdi_sim_info.dt = 0.;
    }else{
    }
  }else{ untested();
    _osdi_sim_info.flags = 0;
    _osdi_sim_info.dt = 0.;
  }

  // Use Gnucap's voltage bounds at the point where OSDI evaluates and
  // linearizes the model. Leave flow and other non-voltage unknowns alone.
  for (int i = 0; i < matrix_nodes(); ++i) {
    _v1[i] = n_(i).v0();
    if (_voltage_nodes[i] && (_v1[i] < _sim->_vmin || _v1[i] > _sim->_vmax)
        && n_(i).m_() != 0) {
      _v1[i] = std::clamp(_v1[i], _sim->_vmin, _sim->_vmax);
      _sim->_limiting = true;
      if (OPT::dampstrategy & dsRANGE) {
        _sim->_fulldamp = true;
      }
    }
  }
  // Update previous state
  if (_num_states){
    for (int i = 0; i < _num_states; ++i){
      _states_1[i] = _states_0[i];
    }
  }else{
  }

  //--------------------------------------------------------------------
  // Zero current solutions
  std::fill_n(_i0, rhs_size(), 0.);
  std::fill_n(_q[0], rhs_size(), 0.);

  trash = 0.;
  _matrix.zero_first();

  //--------------------------------------------------------------------
  // OSDI interface: eval and load into local device storage
  uint32_t const eval_flags = desc->eval(c->osdi_handle(), _osdi_instance, c->osdi_model(), &_osdi_sim_info);

  if (eval_flags & EVAL_RET_FLAG_FATAL) { untested();
    throw Exception(long_label() + ": fatal error in OSDI model evaluation");
  }else{
  }

  if (_sim->analysis_is_tran()) {
    // Retain the initial operating-point charge for the first transient step.
    desc->load_residual_react(_osdi_instance, c->osdi_model(), _q[0]);
  }else{
  }

  if (_sim->analysis_is_tran_dynamic() || _sim->analysis_is_tran_restore()) {
    double const alpha = comp_alpha();
    // OSDI provides the linearized transient RHS and combined Jacobian.
    desc->load_spice_rhs_tran(_osdi_instance, c->osdi_model(), _i0, _v1, alpha);
    desc->load_jacobian_tran(_osdi_instance, c->osdi_model(), alpha);
    // Subtract the numerical reactive derivative from the OSDI RHS.
    differentiate();
  }else{
    desc->load_spice_rhs_dc(_osdi_instance, c->osdi_model(), _i0, _v1);
    desc->load_jacobian_resist(_osdi_instance, c->osdi_model());
  }

#ifndef NDEBUG
  uint32_t* node_mapping = osdi_node_mapping();
  chk_matrix_consistency();
#endif

  // Limiting occured, the current iteration must not be considered converged
  if (eval_flags & EVAL_RET_FLAG_LIM) {
    set_not_converged();
  }else{
    set_converged();
  }

  // TODO: adapt tolerance for current unknonws
  for (int ii = 0; converged() && ii < matrix_nodes(); ++ii){
    set_converged(conchk(_i0[ii], _i1[ii]));
  }
  for (int ii = 0; converged() && ii < matrix_nodes(); ++ii){
    for (int jj = 0; converged() && jj < matrix_nodes(); ++jj){
      if (_matrix.is_allocated(ii,jj)) {
        set_converged(conchk(_matrix(ii, jj).first, _matrix(ii, jj).second));
      }else{ // Entries not written by OSDI should remain zero
        assert(std::abs(_matrix(ii, jj).first) < 1e-20);
        assert(std::abs(_matrix(ii, jj).second) < 1e-20);
      }
    }
  }

  bool needs_load = !converged();
  for (int ii = 0; !needs_load && ii < matrix_nodes(); ++ii){
    needs_load = !conchk(_i0[ii], _i1[ii], 0, OPT::reltol*OPT::loadtol);
  }
  for (int ii = 0; !needs_load && ii < matrix_nodes(); ++ii){
    for (int jj = 0; !needs_load && jj < matrix_nodes(); ++jj){
      if (_matrix.is_allocated(ii,jj)) {
        needs_load = !conchk(_matrix(ii, jj).first, _matrix(ii, jj).second, 0, OPT::reltol*OPT::loadtol);
      }else{
      }
    }
  }
  if (needs_load){
    q_load();
  }else{
  }
  trace1("DEV_OSDI::do_tr()", converged());
  return converged();
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::tr_load()
{
  // OSDI loads collapsed nodes in shared matrix slot
  // Iterate compact indexes to stamp each aggegrate once
  for (int i = 0; i < matrix_nodes(); ++i) {
    for (int j = 0; j < matrix_nodes(); ++j) {
      int const idx = i * matrix_nodes() + j;
      if (_jacobian_mask[idx]) {
        DPAIR& entry = _matrix(i, j);
        tr_load_point(n_(i), n_(j), &entry.first, &entry.second);
      }else{
	// osdi knows it is unused
      }
    }
  }
  // Copy RHS (current residuals) to system
  for (int i = 0; i < matrix_nodes(); ++i) {
    tr_load_source_point(_nodes[i], &_i0[i], &_i1[i]);
  }
}
/*--------------------------------------------------------------------------*/
class qwrap {
  int _idx;
  double** _q;
public:
  qwrap(const qwrap& q) : _idx(q._idx), _q(q._q) {}
  qwrap& operator=(const qwrap& q) { _idx = q._idx; _q = q._q; return *this; }
  qwrap(int i, double** q) : _idx(i), _q(q) {}
  qwrap operator++(int) { qwrap tmp(*this); ++_q; return tmp; }
  double get() const { return (*_q)[_idx]; }
};
// ELEMENT::tr_review_trunc_error() obtains each sample through getf0().
template<>
double getf0(qwrap value) { return value.get(); }
}
/*--------------------------------------------------------------------------*/
TIME_PAIR DEV_OSDI::tr_review()
{
  COMPONENT::tr_review(); // skip ELEMENT
  if (_method_a == mEULER) {
    // Backward Euler, no step control, take it as it comes
  }else{
    double timestep = NEVER;
    // Loop, because each equation may have a reactive contribution
    // TODO: use OsdiNode.react_residual_off
    for (int i = 0; i < matrix_nodes(); ++i) {
      if (n_(i).m_() != 0) { // Skip ground
        // BUG: tr_review_trunc_error() uses chgtol for all reactive contributions
        // but reactive residuals can be flux or other non-charge quantities
        // TODO: OsdiNode::residual_units to select unit-aware tol
        timestep = std::min(timestep, tr_review_trunc_error(qwrap(i, _q)));
      }else{
      }
    }

    if (tr_review_check(timestep)) {
    }else{
      _time_by.set_nok();
    }
    _time_by.min_dt_estimate(timestep);
  }
  return _time_by;
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::tr_advance()
{
  trace1("DEV_OSDI::tr_advance()", this);
  ELEMENT::tr_advance();
  update_sim_info();
  for (int i = OPT::_keep_time_steps-1; i > 0; --i) {
    std::copy_n(_q[i-1], rhs_size(), _q[i]);
    std::copy_n(_dqdt[i-1], matrix_nodes(), _dqdt[i]);
  }
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::tr_regress()
{
  ELEMENT::tr_regress();
  update_sim_info();
}
/*--------------------------------------------------------------------------*/
double DEV_OSDI::tr_probe_num(const std::string& x) const
{
  trace2("DEV_OSDI::tr_probe_num", x, this);
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();
  assert(c->_opvar_lookup);

  auto opvar_it = c->_opvar_lookup->find(x);
  // If x is outputvar, access value through OSDI abi
  if (opvar_it != c->_opvar_lookup->end()){
    int idx = opvar_it->second;
    OsdiParamOpvar& opvar = desc->param_opvar[idx];
    assert((opvar.flags & PARA_KIND_MASK) == static_cast<uint32_t>(PARA_KIND_OPVAR));
    void* ptr = desc->access(_osdi_instance, c->osdi_model(), idx, ACCESS_FLAG_READ);

    switch (opvar.flags & PARA_TY_MASK){
      case PARA_TY_REAL:
        return *static_cast<double*>(ptr);
      case PARA_TY_INT: untested();
        return static_cast<double>(*static_cast<int*>(ptr));
      case PARA_TY_STR: untested();
        error(bWARNING,
          "Can't probe string typed outvar '%s' \n",
          x.c_str()
        );
        return NOT_VALID;
      default: untested();
        error(bDANGER,
          "Invalid type for output variable '%s'\n",
          x.c_str()
        );
        assert(false);
        return NOT_VALID;
    }
  }else{
  }
  // If x is not an outputvar, fallback
  return STORAGE::tr_probe_num(x);
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::ac_begin()
{
  STORAGE::ac_begin();
  assert(_osdi_instance);
  assert(_sim_info_ready);

  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  _osdi_sim_info.abstime = _sim->_time0;
  _osdi_sim_info.dt = 0.;
  _osdi_sim_info.flags = AC_FLAGS;
  if (desc->num_noise_src > 0) {
    _osdi_sim_info.flags |= CALC_NOISE;
  }else{
  }

  // Prepare the operating-point state once for small-signal evaluation.
  if (_num_states > 0) {
    std::copy_n(_states_0, _num_states, _states_1);
  }else{
  }

  // Eval small-signal coefficients once for the entire sweep.
  uint32_t const eval_flags = desc->eval(c->osdi_handle(), _osdi_instance, c->osdi_model(), &_osdi_sim_info);
  if (eval_flags & EVAL_RET_FLAG_FATAL) { untested();
    throw Exception(long_label() + ": fatal error in OSDI model evaluation");
  }else{
  }
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::ac_iwant_matrix()
{
  for (int i = 0; i < matrix_nodes(); ++i) {
    for (int j = 0; j < matrix_nodes(); ++j) {
      if(_matrix.is_allocated(i, j)){
	_sim->_acx.iwant(n_(i).m_(), n_(j).m_());
      }
    }
  }
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::do_ac()
{
  assert(_osdi_instance);
  assert(_sim_info_ready);

  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();

  _matrix.zero();
  trash = 0.;

  // Load real and imaginary parts into local matrix storage for given freq
  desc->load_jacobian_resist(_osdi_instance, c->osdi_model());
  desc->load_jacobian_react(_osdi_instance, c->osdi_model(), _sim->_jomega.imag());
}
/*--------------------------------------------------------------------------*/
void DEV_OSDI::ac_load()
{
  for (int i = 0; i < matrix_nodes(); ++i) {
    for (int j = 0; j < matrix_nodes(); ++j) {
      int const idx = i * matrix_nodes() + j;
      if (_jacobian_mask[idx]) {
        DPAIR const& entry = _matrix(i, j);
        ac_load_point(n_(i), n_(j), COMPLEX(entry.first, entry.second));
      }
    }
  }
#ifndef NDEBUG
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  OsdiDescriptor const* desc = c->osdi_descriptor();
  uint32_t const* node_mapping = osdi_node_mapping();
  chk_matrix_consistency();
#endif
}
/*--------------------------------------------------------------------------*/
COMPLEX DEV_OSDI::noise_transfer_at_node(uint32_t osdi_node) const
{
  // Ground cannot index the node mapping.
  if (osdi_node == GROUND_NODE_) {
    return COMPLEX(0., 0.); // BUG
  }else{
  }
  uint32_t const j = osdi_node_mapping()[osdi_node];
  uint32_t const ground_index = matrix_nodes();
  assert(j <= ground_index);
  // Nodes collapsed to ground map to a scratch buffer, not an n_() entry.
  if (j == ground_index) {
    return COMPLEX(0., 0.);
  }else{
  }
  return _sim->_noise[n_(j).m_()];
}
/*--------------------------------------------------------------------------*/
// BUG: common?
double DEV_OSDI::noise_num(const std::string& name) const
{
  assert(_sim_info_ready);
  auto c = prechecked_cast<COMMON_OSDI const*>(common());
  assert(c);
  const OsdiDescriptor* desc = c->osdi_descriptor();
  assert(desc->noise_sources);
  assert(_osdi_instance);
  assert(_sim->_noise);
  std::vector<double> densities(desc->num_noise_src, 0.); // dynamic?
  // Load the device's noise sources power spectra into temp storage
  if(desc->num_noise_src){
    desc->load_noise(_osdi_instance, c->osdi_model(), _sim->_freq, densities.data());
  }else{
  }
  // Iterate over device's noise sources and add requested contributions
  double power = 0.;
  for (uint32_t i = 0; i < desc->num_noise_src; ++i) {
    const OsdiNoiseSource& source = desc->noise_sources[i];
    if (name.empty() || (source.name && name == source.name)) {
      COMPLEX const transfer_1 = noise_transfer_at_node(source.nodes.node_1);
      COMPLEX const transfer_2 = noise_transfer_at_node(source.nodes.node_2);
      power += densities[i] * std::norm(transfer_1 - transfer_2);
    }else{
    }
  }
  // BUG explicit mfactor
  return mfactor() * power;
}
/*--------------------------------------------------------------------------*/
class CMD_OSDI : public CMD {
public:
  void do_it(CS& cmd, CARD_LIST* Scope) override;
  std::string help_text() const override {
    return
      "load_osdi command\n"
      "Loads an OSDI library or the .osdi libraries in a directory\n"
      "Syntax: load_osdi <file.osdi|directory>\n";
  }
private:
  //--------------------------------------------------------------------
  // files and device storage
  std::map<std::string, void*> _attached_files;
  struct DEVICE_INSTALL {
    std::unique_ptr<COMMON_OSDI> common;
    std::unique_ptr<DEV_OSDI> prototype;
    std::unique_ptr<DISPATCHER<CARD>::INSTALL> registration;
  };
  std::vector<DEVICE_INSTALL> _device_installs;
  //--------------------------------------------------------------------
  // load osdi files and register devices
  void load_or_unload(CS& cmd, CARD_LIST const* Scope);
  void tach_dir(CS& cmd, std::string const& dirname, DIRECTORY const& dir,
                CARD_LIST const* Scope, size_t here);
  void attach_file(CS& cmd, std::string const& file_name,
                   CARD_LIST const* Scope, int flags, size_t here);
  bool setup_osdi_file(CS& cmd, void* handle, std::string const& file_name);
  void check_osdi_version(CS& cmd, void* Handle, std::string const& Path);
  bool init_osdi_limits(CS& cmd, void* Handle, std::string const& Path);
  bool init_osdi_random(CS& cmd, void* Handle, std::string const& Path);
  bool register_osdi_devices(CS& cmd, void* Handle, std::string const& Path);
  std::vector<OsdiDescriptor*> extract_descriptor_vector(void* Handle);
  //--------------------------------------------------------------------
  // logging callback
  static void gnucap_osdi_log(void* Handle, char* msg, uint32_t lvl);
  void init_osdi_log(void* Handle);
} p_osdi;
DISPATCHER<CMD>::INSTALL d_osdi(&command_dispatcher, "load_osdi", &p_osdi);
/*--------------------------------------------------------------------------*/
void CMD_OSDI::do_it(CS& cmd, CARD_LIST* Scope)
{
  assert(Scope);
  if(Scope != &CARD_LIST::card_list) { untested();
    // ... optional: reject non-top scope ...
  }else{
  }

  load_or_unload(cmd, Scope);
}
/*--------------------------------------------------------------------------*/
void CMD_OSDI::load_or_unload(CS& cmd, CARD_LIST const* Scope)
{
  size_t here = cmd.cursor();
  std::string short_file_name;
  cmd >> short_file_name;
  if (short_file_name == "") {
    // TODO: list loaded files, as c_attach does
    cmd.warn(bDANGER, cmd.cursor(), "missing file path");
  }else{
    std::string full_file_name;
    if (strchr(ENDDIR, short_file_name[0]) || short_file_name[0]=='.'){
      if (OS::access_ok(short_file_name, R_OK)) {
        // found it, local or root
        full_file_name = short_file_name;
      }else{
        cmd.reset(here);
        throw Exception_CS("can't find '" + short_file_name + "'", cmd);
      }
    }else{
      // TODO: set path
      std::string path = "";
      full_file_name = findfile(short_file_name, path, R_OK);
      if (full_file_name != "") { untested();
        // found it, with search
      }else{
        cmd.reset(here);
        throw Exception_CS("can't find '" + short_file_name + "'", cmd);
      }
    }
    DIRECTORY dir(full_file_name);
    if (dir.exists()) {
      tach_dir(cmd, full_file_name, dir, Scope, here);
    }else{
      attach_file(cmd, full_file_name, Scope, RTLD_NOW, here);
    }
  }
}
/*--------------------------------------------------------------------------*/
void CMD_OSDI::tach_dir(CS& cmd, std::string const& dirname, DIRECTORY const& dir,
                        CARD_LIST const* Scope, size_t here)
{
  // Follow c_attach's directory loading order, selecting OSDI libraries.
  const std::string suffix(".osdi");
  std::vector<std::string> libraries;
  for (auto entry = dir.begin(); entry != dir.end(); ++entry) {
    std::string name = entry->d_name;
    if (name.size() >= suffix.size()
        && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
      std::string path = dirname + "/" + name;
      struct stat info;
      if (::stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode)) {
        libraries.push_back(path);
      }
    }
  }

  if (libraries.empty()) {
    cmd.reset(here);
    throw Exception_CS("no .osdi libraries in '" + dirname + "'", cmd);
  }
  std::sort(libraries.begin(), libraries.end());
  for (auto const& path : libraries) {
    attach_file(cmd, path, Scope, RTLD_NOW, here);
  }
}
/*--------------------------------------------------------------------------*/
void CMD_OSDI::attach_file(CS& cmd, std::string const& file_name,
                          CARD_LIST const* Scope, int flags, size_t here)
{
  // a name to look for
  // check if already loaded
  assert(flags);
  if (void* handle = _attached_files[file_name]) {itested();
    (void)handle;
    if (Scope->is_empty()) {itested();
#if 0 // TODO: implement replacement
      cmd.warn(bDANGER, here, "\"" + file_name + "\": already loaded, replacing");
      int err = dlclose(handle);

      trace2("detachhandle dlclose", file_name, err);
      _attached_files[file_name] = nullptr;
#endif
    }else{
      cmd.reset(here);
      throw Exception_CS("already loaded, cannot replace when there is a circuit", cmd);
    }
    return;
  }else{
  }

  if (!flags) { untested();
  }else if (void* handle = dlopen(file_name.c_str(), flags)) {
    bool success = setup_osdi_file(cmd, handle, file_name);
    if (success) {
      _attached_files[file_name] = handle; // Cache handle
    }else{ untested();
      dlclose(handle);
    }
  }else{
    throw Exception_CS(dlerror(), cmd);
  }
}
/*--------------------------------------------------------------------------*/
bool CMD_OSDI::setup_osdi_file(
    CS& cmd, void* handle, std::string const& file_name)
{
  try {
    check_osdi_version(cmd, handle, file_name);
    bool success = init_osdi_limits(cmd, handle, file_name);
    success = success && init_osdi_random(cmd, handle, file_name);
    success = success && register_osdi_devices(cmd, handle, file_name);
    if (success) {
      init_osdi_log(handle);
    }else{
    }
    return success;
  }catch (...) { untested();
    incomplete();
    dlclose(handle);
    throw;
  }
}
/*--------------------------------------------------------------------------*/
void CMD_OSDI::check_osdi_version(CS& cmd, void* Handle, std::string const& Path)
{
  auto* major = static_cast<uint32_t*>(dlsym(Handle, "OSDI_VERSION_MAJOR"));
  auto* minor = static_cast<uint32_t*>(dlsym(Handle, "OSDI_VERSION_MINOR"));

  if (!major || !minor || *major != 0 || (*minor != 4 && *minor != 5)) { untested();
    throw Exception_CS("unsupported OSDI version in '" + Path +
                       "' (requires 0.4 or 0.5)", cmd);
  }else{
  }

  auto* descriptor_size = static_cast<uint32_t*>(dlsym(Handle, "OSDI_DESCRIPTOR_SIZE"));
  if (!descriptor_size) { untested();
    throw Exception_CS("missing OSDI descriptor size in '" + Path + "'", cmd);
  }else{
  }
  // Require all fields shared by 0.4 and 0.5 descriptor layouts
  if (*descriptor_size < offsetof(OsdiDescriptor, unknown_nature)) { untested();
    throw Exception_CS("OSDI descriptor too small in '" + Path + "'", cmd);
  }else{
  }
}
/*--------------------------------------------------------------------------*/
bool CMD_OSDI::init_osdi_random(CS& cmd, void* Handle, std::string const& Path)
{
  auto* table = static_cast<OsdiRandomTable*>(dlsym(Handle, "OSDI_RANDOM_TABLE"));
  auto* size = static_cast<uint32_t const*>(dlsym(Handle, "OSDI_RANDOM_TABLE_SIZE"));
  if (!table && !size) {
    return true;
  }
  if (!table || !size || *size < sizeof(OsdiRandomTable)) {
    cmd.warn(bDANGER, cmd.cursor(), "invalid OSDI random table in '" + Path + "'");
    return false;
  }
  table->normal = osdi_rdist_normal;
  return true;
}
/*--------------------------------------------------------------------------*/
bool CMD_OSDI::init_osdi_limits(CS& cmd, void* Handle, std::string const& Path)
{
  auto* table = (OsdiLimFunction*)dlsym(Handle, "OSDI_LIM_TABLE");
  auto* count = (uint32_t*)dlsym(Handle, "OSDI_LIM_TABLE_LEN");

  if (!table && !count) {
    return true;
  }else{
  }
  if (!count || (*count > 0 && !table)) { untested();
    cmd.warn(bDANGER, cmd.cursor(), "invalid OSDI limiter table in '" + Path + "'");
    return false;
  }else{
  }

  for (uint32_t i = 0; i < *count; ++i) {
    OsdiLimFunction& request = table[i];
    if (!request.name) { untested();
      cmd.warn(bDANGER, cmd.cursor(), "unnamed OSDI limiter function in '" + Path + "'");
      return false;
    }else{
    }

    bool found = false;
    for (auto const& entry : gnucap_limit_functions) {
      if (std::strcmp(request.name, entry.name) == 0) {
        if (request.num_args != entry.num_args) { untested();
          cmd.warn(bDANGER, cmd.cursor(), "OSDI limiter '" + std::string(request.name)
            + "' expects " + std::to_string(entry.num_args) + " arguments, got "
            + std::to_string(request.num_args));
          return false;
        }else{
          request.func_ptr = entry.func_ptr;
          found = true;
          break;
        }
      }else{
      }
    }

    if (!found) { untested();
      // OSDI 0.3 section 4.2.2 specifies a warning and a null callback for
      // unknown limiters; the compiled model should return the input unchanged.
      // BUG OpenVAF-reloaded emits external limiter calls without a
      // null-pointer check, so throw here
      throw Exception_CS("unsupported OSDI limiter '"
        + std::string(request.name) + "' in '" + Path + "'", cmd);
    }else{
    }
  }
  return true;
}
/*--------------------------------------------------------------------------*/
bool CMD_OSDI::register_osdi_devices(CS& cmd, void* Handle, std::string const& Path)
{
  auto descriptors = extract_descriptor_vector(Handle);

  if (descriptors.empty()){ untested();
    std::string msg = "can't register devices in '" + Path + "'";
    cmd.warn(bDANGER, cmd.cursor(), msg);
    return false;
  }else{
  }

  // Model construction can reject OOMR metadata before registration.
  std::vector<std::unique_ptr<COMMON_OSDI>> commons;
  commons.reserve(descriptors.size());
  for (auto* descriptor : descriptors) {
    commons.push_back(std::make_unique<COMMON_OSDI>(Handle, descriptor));
  }

  _device_installs.reserve(_device_installs.size() + descriptors.size());
  for (size_t i = 0; i < descriptors.size(); ++i) {
    auto prototype = std::make_unique<DEV_OSDI>();
    prototype->attach_osdi_common(commons[i].get());
    const char* name = descriptors[i]->name;
    auto registration = std::make_unique<DISPATCHER<CARD>::INSTALL>(
        &device_dispatcher, name, prototype.get());
    assert(device_dispatcher[name] == prototype.get());
    _device_installs.push_back({std::move(commons[i]), std::move(prototype), std::move(registration)});
  }
  return true;
}
/*--------------------------------------------------------------------------*/
std::vector<OsdiDescriptor*> CMD_OSDI::extract_descriptor_vector(void* Handle)
{
  auto** descriptors_base = (OsdiDescriptor**)dlsym(Handle, "OSDI_DESCRIPTORS");
  auto* count_ptr = (uint32_t*)dlsym(Handle, "OSDI_NUM_DESCRIPTORS");
  auto* size_ptr = (uint32_t*)dlsym(Handle, "OSDI_DESCRIPTOR_SIZE");

  if(!descriptors_base || !count_ptr || !size_ptr) { untested();
    return {};
  }else{
  }

  uint32_t count = *count_ptr;
  uint32_t _descriptorsize = *size_ptr;

  std::vector<OsdiDescriptor*> result;
  result.reserve(count);

  char* ptr = reinterpret_cast<char*>(descriptors_base);
  for (uint32_t i = 0; i < count; i++) {
    result.push_back(reinterpret_cast<OsdiDescriptor*>(ptr));
    ptr += _descriptorsize;
  }
  return result;
}
/*--------------------------------------------------------------------------*/
// osdi_log defaults to null and MUST to be implemented by the simulator
void CMD_OSDI::init_osdi_log(void* Handle)
{
  auto* log_sym = (void (**)(void*, char*, uint32_t))dlsym(Handle, "osdi_log");
  assert(log_sym);
  *log_sym = &gnucap_osdi_log;
}
/*--------------------------------------------------------------------------*/
// Gnucap's OSDI logging callback
extern "C" void CMD_OSDI::gnucap_osdi_log(void*, char* msg, uint32_t lvl)
{
  int badness = bWARNING;
  std::string message = "VA unknown: ";
  switch (lvl & LOG_LVL_MASK) {
    case LOG_LVL_DISPLAY: untested(); badness = bLOG;     message = "OSDI: "; break;
    case LOG_LVL_DEBUG: untested();   badness = bDEBUG;   message = "OSDI debug: "; break;
    case LOG_LVL_INFO: untested();    badness = bLOG;     message = "OSDI info: "; break;
    case LOG_LVL_WARN: badness = bWARNING; message = "OSDI warn: "; break;
    case LOG_LVL_ERR: untested();     badness = bDANGER;  message = "OSDI error: "; break;
    case LOG_LVL_FATAL:   badness = bDANGER;  message = "OSDI fatal: "; break;
  default: untested(); break;
  }

  bool const format_error = (lvl & LOG_FMT_ERR) != 0;
  if (format_error) { untested();
    message += "message formatting error: ";
  }else{
  }

  message += msg ? msg : "(null)";

  if (message.back() != '\n') { untested();
    message += '\n';
  }else{
  }
  error(badness, message);
  // OpenVAF's random setup errors pass a string literal without LOG_FMT_ERR.
  Dl_info message_storage;
  bool const static_message = msg && (lvl & LOG_LVL_MASK) == LOG_LVL_FATAL
                              && dladdr(msg, &message_storage);
  if (!format_error && !static_message) {
    std::free(msg);
  }else{ untested();
  }
}
/*--------------------------------------------------------------------------*/
/*--------------------------------------------------------------------------*/
// vim:ts=8:sw=2:noet:
