#pragma once
// A deployment's own wire vocabulary, applied at the transport.
//
// Hanabi's code speaks the generic contract in docs/SERVER_API.md. A
// server that predates that contract may spell a GraphQL field, an enum,
// an input key or a journal field differently, and those spellings belong
// in the reader's private endpoint, not in this program. `wire_names`
// maps Hanabi's name to the server's; `wire_queries` replaces a whole
// document when the shape differs, keyed by operation name. No map means
// the generic contract, byte for byte.
#include <map>
#include <string>
#include "../../vendor/nlohmann/json.hpp"
namespace api::wire_names {
using json=nlohmann::json; using Map=std::map<std::string,std::string>;
inline bool word_char(char c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_';}
inline std::string words(std::string text,const Map& names){
 // Longest first isn't needed: whole-word matches can't overlap a longer
 // identifier, because the longer one's extra characters are word chars.
 for(const auto& [from,to]:names){ if(from.empty())continue; std::string out; size_t i=0;
  while(true){ size_t p=text.find(from,i); if(p==std::string::npos){out+=text.substr(i);break;}
   bool left=p==0||!word_char(text[p-1]); size_t e=p+from.size(); bool right=e==text.size()||!word_char(text[e]);
   out+=text.substr(i,p-i); out+=left&&right?to:from; i=e; } text=std::move(out); }
 return text; }
inline Map reversed(const Map& names){Map out; for(auto&[a,b]:names) if(!b.empty())out.emplace(b,a); return out;}
inline json translate(const json& in,const Map& names,bool all_values,const std::string& parent=""){
 if(names.empty())return in;
 if(in.is_object()){json out=json::object(); for(auto&[k,v]:in.items()){auto it=names.find(k); std::string key=it==names.end()?k:it->second; out[key]=translate(v,names,all_values,k);} return out;}
 if(in.is_array()){json out=json::array(); for(auto&v:in)out.push_back(translate(v,names,all_values,parent)); return out;}
 if(in.is_string()){ std::string s=in.get<std::string>();
  // Variables and previews travel as JSON in a string; translate inside.
  if(!s.empty()&&(s.front()=='{'||s.front()=='[')){json nested=json::parse(s,nullptr,false); if(!nested.is_discarded())return translate(nested,names,all_values,parent).dump();}
  static const char* token_keys[]={"__typename","code","type","link_type","origin_application","space_type","visibility","kind","usecase","surface","role"};
  bool token=all_values; for(auto k:token_keys)token=token||parent==k;
  auto it=names.find(s); if(token&&it!=names.end())return it->second; }
 return in; }
inline std::string operation(const std::string& doc){
 for(const char* kw:{"query ","mutation "}){size_t p=doc.find(kw); if(p!=std::string::npos){p+=std::string(kw).size(); size_t e=p; while(e<doc.size()&&word_char(doc[e]))++e; return doc.substr(p,e-p);}} return {}; }
inline std::string graphql_body(const std::string& body,const Map& names,const Map& queries){
 json root=json::parse(body,nullptr,false); if(!root.is_object()||!root.contains("query_text"))return body;
 std::string doc=root["query_text"].get<std::string>(); auto q=queries.find(operation(doc));
 root["query_text"]=q!=queries.end()?q->second:words(doc,names);
 if(root.contains("variables")&&root["variables"].is_string()){json v=json::parse(root["variables"].get<std::string>(),nullptr,false); if(!v.is_discarded())root["variables"]=translate(v,names,true).dump();}
 return root.dump(); }
} // namespace api::wire_names
