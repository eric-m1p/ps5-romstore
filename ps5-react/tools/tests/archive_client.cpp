#include <dirent.h>
#include "archives.hpp"
#include "archive_preflight.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>
// ARCHIVE_TRACE=1 prints the extraction steps, the throughput breakdown among them.
void archives::trace(const char* step,const char* detail){if(std::getenv("ARCHIVE_TRACE"))std::cerr<<step<<" "<<detail<<"\n";}
// ARCHIVE_PIPELINE_BYTES=0 exercises the inline writer.
std::size_t archives::pipeline_bytes(){const char* v=std::getenv("ARCHIVE_PIPELINE_BYTES");return v?std::strtoull(v,nullptr,10):32u<<20;}
// ARCHIVE_NO_MEMORY=1 reports a heap without room for an in-process extraction.
bool archives::hold_memory(bool hold){return !hold||!std::getenv("ARCHIVE_NO_MEMORY");}
// ARCHIVE_DOWNLOADING=1 asks rar-extract for the thread count used while downloads run.
bool archives::downloading(){return std::getenv("ARCHIVE_DOWNLOADING")!=nullptr;}
// A test stands in for a download to <path> by writing "<prefix> <total>" to <path>.avail; removing it ends the download.
bool archives::download_progress(const std::string& path,std::uint64_t& prefix,std::uint64_t& total){
 std::ifstream in(path+".avail");unsigned long long p=0,t=0;if(!(in>>p>>t))return false;prefix=p;total=t;return true;}
// file://<path> URLs only: the range is read from that file.
bool archives::fetch_range(const std::string& url,const std::vector<std::string>&,std::uint64_t offset,std::uint64_t length,std::string& out,std::string& error,const std::atomic<bool>&){
 if(url.rfind("file://",0)!=0){error="tests fetch file:// URLs only";return false;}
 std::ifstream in(url.substr(7),std::ios::binary);in.seekg(std::streamoff(offset));out.assign(length,'\0');
 if(!in.read(out.data(),std::streamsize(length))){error="short range";return false;}return true;}
// True once `s` has ended. ARCHIVE_PHASES=1 prints to stderr each phase the polls see, then the files synced
// of the total and the declared total at the end.
bool ended(const archives::Snapshot& s){
 const bool last=s.state=="completed"||s.state=="failed"||s.state=="cancelled";
 static std::string seen;if(!std::getenv("ARCHIVE_PHASES"))return last;
 if(s.phase!=seen)std::cerr<<"phase "<<(seen=s.phase)<<"\n";
 if(last){std::cerr<<"synced "<<s.synced<<"/"<<s.sync_total<<"\ntotal "<<s.total<<"\n";seen.clear();}
 return last;}
bool archives::list_directory(const char* path,void(*visit)(const char*,void*),void* user){
 DIR* d=opendir(path);if(!d)return false;while(auto* e=readdir(d))visit(e->d_name,user);closedir(d);return true;}
int main(int argc,char** argv){
 if(argc>2&&std::string(argv[1])=="preflight"){
  std::cout<<archives::preflight(std::vector<std::string>(argv+2,argv+argc))<<"\n";return 0;}
 if(argc>2&&std::string(argv[1])=="inspect"){
  int first=2;
  if(argc>4&&std::string(argv[2])=="--budget"){archives::inspect_budget=std::chrono::milliseconds(std::stol(argv[3]));first=4;}
  const auto inspection=archives::inspect(std::vector<std::string>(argv+first,argv+argc));
  std::cout<<inspection.kind<<"\n"<<inspection.refusal<<"\n"<<inspection.game<<"\n"<<inspection.unit<<"\n"<<inspection.title<<"\n"<<(inspection.unknown?"unknown":"")<<"\n";return 0;}
 // inspect-soon <delay ms> <path>: three calls as the render thread makes them, against a worker that
 // pauses <delay ms> before each read; prints kind, refusal and pending for each.
 if(argc==4&&std::string(argv[1])=="inspect-soon"){
  archives::inspect_delay=std::chrono::milliseconds(std::stol(argv[2]));
  const std::vector<std::string> sources{argv[3]};
  const auto show=[&]{const auto [inspection,pending]=archives::inspect_soon(sources,std::chrono::milliseconds(25));
   std::cout<<inspection.kind<<"|"<<inspection.refusal<<"|"<<(pending?"pending":"done")<<"\n";};
  show();std::this_thread::sleep_for(archives::inspect_delay+std::chrono::milliseconds(500));show();show();
  archives::stop();return 0;}
 // serve: one extraction per line of standard input, all in this process, each "<destination> <limit> <password>
 // <stream 0|1> <cancel after ms, or -1> <source>..." split by tabs; answers "<state> <written> <error>" likewise.
 if(argc==2&&std::string(argv[1])=="serve"){
  for(std::string line;std::getline(std::cin,line);){
   std::vector<std::string> fields;std::stringstream in(line);for(std::string f;std::getline(in,f,'\t');)fields.push_back(f);
   archives::Request r;r.destination=fields.at(0);r.max_bytes=std::stoull(fields.at(1));r.password=fields.at(2);r.stream=fields.at(3)=="1";
   const long cancel_after=std::stol(fields.at(4));r.sources.assign(fields.begin()+5,fields.end());
   std::string error;const auto id=archives::enqueue(std::move(r),error);const auto started=std::chrono::steady_clock::now();
   bool done=!id;if(done)std::cout<<"failed\t0\t"<<error<<std::endl;
   while(!done){
    for(const auto& s:archives::poll())if(ended(s)){std::cout<<s.state<<"\t"<<s.written<<"\t"<<s.error<<std::endl;done=true;}
    if(cancel_after>=0&&std::chrono::steady_clock::now()-started>=std::chrono::milliseconds(cancel_after))archives::cancel(id);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));}}
  archives::stop();return 0;}
 if(argc<4)return 2;
 archives::Request request;request.destination=argv[1];request.max_bytes=std::stoull(argv[2]);
 // --stream: later volumes may appear while it runs; --cancel-after <ms> cancels it then; --again <worker>
 // runs the same request once more in this process with that rar-extract.
 long cancel_after=-1;const char* again=nullptr;
 for(int i=3;i<argc;i++){
  if(std::string(argv[i])=="--password"&&i+1<argc)request.password=argv[++i];
  else if(std::string(argv[i])=="--stream")request.stream=true;
  else if(std::string(argv[i])=="--tail-url"&&i+1<argc)request.tail_url=argv[++i];
  else if(std::string(argv[i])=="--cancel-after"&&i+1<argc)cancel_after=std::stol(argv[++i]);
  else if(std::string(argv[i])=="--again"&&i+1<argc)again=argv[++i];
  else request.sources.emplace_back(argv[i]);
 }
 const auto copy=request;
 std::string error;auto id=archives::enqueue(std::move(request),error);
 if(!id){std::cout<<"failed\n"<<error;return 0;}
 auto started=std::chrono::steady_clock::now();
 while(true){for(const auto& s:archives::poll())if(ended(s)){
  // ARCHIVE_ARTIFACTS=1 prints the installable files found to stderr, one per line.
  if(std::getenv("ARCHIVE_ARTIFACTS"))for(const auto& path:s.artifacts)std::cerr<<"artifact "<<path<<"\n";
  std::cout<<s.state<<"\n"<<s.written<<"\n"<<s.error;
  if(!again){archives::stop();return 0;}
  std::cout<<"\n";setenv("PS5_REACT_RAR_WORKER",again,1);again=nullptr;cancel_after=-1;
  if(!(id=archives::enqueue(copy,error))){std::cout<<"failed\n"<<error;return 0;}
  started=std::chrono::steady_clock::now();}
 if(cancel_after>=0&&std::chrono::steady_clock::now()-started>=std::chrono::milliseconds(cancel_after)){archives::cancel(id);cancel_after=-1;}
 std::this_thread::sleep_for(std::chrono::milliseconds(10));}
}
