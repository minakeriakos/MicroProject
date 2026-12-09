#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
/* Win32's registry type macro collides with the simulator's register enum. */
#undef REG_NONE
#include "starter.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <ctype.h>

enum { UI_OPEN=101, UI_STEP, UI_RESET, UI_RUN, UI_MODE, UI_APPLY, UI_VIEW };
typedef struct {
    SimState *sim;
    HWND output, step, reset, run, mode, settings, diagram, toggle;
    bool graphical;
    char path[MAX_PATH];
    SimConfig config;
    unsigned counter;
    size_t hits, misses;
} App;

static void append(char *buffer, size_t capacity, size_t *used, const char *format, ...)
{
    if (*used >= capacity-1) return;
    va_list args;
    va_start(args, format);
    int n=vsnprintf(buffer+*used,capacity-*used,format,args);
    va_end(args);
    if(n>=0) { size_t available=capacity-*used-1; *used+=(size_t)n<available?(size_t)n:available; }
}
static const char *unit_name(UnitKind u)
{
    const char *names[]={"FP Add","FP Multiply","Integer","Branch","Load Buffer","Store Buffer"};
    return (unsigned)u<UNIT_COUNT?names[u]:"Unknown";
}
static const char *status_name(SlotStatus s)
{
    switch(s) {
    case SLOT_FREE:return "Free"; case SLOT_HELD:return "Held";
    case SLOT_WAITING:return "Waiting"; case SLOT_EXECUTING:return "Executing";
    case SLOT_WAITING_FOR_CDB:return "Waiting CDB"; default:return "Unknown";
    }
}
static const char *stall_name(StallReason s)
{
    switch(s) {
    case STALL_NO_SLOT:return "No free slot"; case STALL_OPERAND:return "Operand not ready";
    case STALL_MEMORY_ORDER:return "Memory order"; case STALL_MEMORY_PORT:return "Memory port";
    case STALL_UNRESOLVED_BRANCH:return "Unresolved branch"; case STALL_IN_ORDER:return "In-order stall";
    default:return "-";
    }
}
static void reg_name(RegisterRef r,char *out,size_t n)
{
    if(r.bank==REG_NONE) snprintf(out,n,"-");
    else snprintf(out,n,"%c%u",r.bank==REG_FP?'F':'R',(unsigned)r.index);
}
static void instruction_text(const Instruction *in,char *out,size_t n)
{
    char d[16],a[16],b[16];
    reg_name(in->dst,d,sizeof d); reg_name(in->src[0],a,sizeof a); reg_name(in->src[1],b,sizeof b);
    const char *op=isa_opcode_name(in->opcode);
    switch(in->opcode) {
    case OP_ADDI:case OP_SUBI: snprintf(out,n,"%s %s, %s, #%" PRId64,op,d,a,in->immediate);break;
    case OP_LW:case OP_LD:case OP_L_S:case OP_L_D: snprintf(out,n,"%s %s, %" PRId64 "(%s)",op,d,in->immediate,a);break;
    case OP_SW:case OP_SD:case OP_S_S:case OP_S_D: snprintf(out,n,"%s %s, %" PRId64 "(%s)",op,b,in->immediate,a);break;
    case OP_BEQ:case OP_BNE: snprintf(out,n,"%s %s, %s, PC %zu",op,a,b,in->target);break;
    case OP_BEQZ:case OP_BNEZ: snprintf(out,n,"%s %s, PC %zu",op,a,in->target);break;
    default: snprintf(out,n,"%s %s, %s, %s",op,d,a,b);break;
    }
}
static void value_text(Value v,char *out,size_t n)
{
    if(v.kind==VALUE_FP) snprintf(out,n,"%.6g",v.as.fp);
    else if(v.kind==VALUE_INT) snprintf(out,n,"%" PRId64,(int64_t)v.as.integer_bits);
    else snprintf(out,n,"-");
}

/* Lecture-style architecture, drawn from the current borrowed snapshot. */
static void panel(HDC dc,int x,int y,int w,int h,COLORREF color,const char *label)
{
    RECT r={x,y,x+w,y+h}; HBRUSH b=CreateSolidBrush(color);
    FillRect(dc,&r,b); DeleteObject(b); FrameRect(dc,&r,(HBRUSH)GetStockObject(GRAY_BRUSH));
    SetTextColor(dc,RGB(25,40,60)); SetBkMode(dc,TRANSPARENT);
    InflateRect(&r,-4,-2); DrawTextA(dc,label,-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
}
static void wire(HDC dc,int x,int y,int a,int b,COLORREF color)
{
    HPEN p=CreatePen(PS_SOLID,2,color); HGDIOBJ old=SelectObject(dc,p);
    MoveToEx(dc,x,y,NULL); LineTo(dc,a,b); SelectObject(dc,old); DeleteObject(p);
}
static void arrow(HDC dc,int x,int y,int end,COLORREF c)
{
    wire(dc,x,y,x,end,c); wire(dc,x-5,end-7,x,end,c); wire(dc,x+5,end-7,x,end,c);
}
static COLORREF slot_color(SlotStatus s)
{
    switch(s){case SLOT_EXECUTING:return RGB(165,210,255);case SLOT_WAITING:return RGB(255,225,155);
    case SLOT_WAITING_FOR_CDB:return RGB(170,235,190);case SLOT_HELD:return RGB(220,200,250);default:return RGB(235,239,244);}
}
static LRESULT CALLBACK diagram_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    if(msg!=WM_PAINT)return DefWindowProcA(w,msg,wp,lp);
    PAINTSTRUCT ps; HDC dc=BeginPaint(w,&ps); RECT r; GetClientRect(w,&r);
    FillRect(dc,&r,(HBRUSH)GetStockObject(WHITE_BRUSH));
    App *app=(App *)GetWindowLongPtrA(GetParent(w),GWLP_USERDATA);
    SetMapMode(dc,MM_ANISOTROPIC); SetWindowExtEx(dc,1000,720,NULL); SetViewportExtEx(dc,r.right,r.bottom,NULL);
    HFONT font=CreateFontA(-15,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,0,0,"Segoe UI"); HGDIOBJ old=SelectObject(dc,font);
    COLORREF gray=RGB(120,135,150), pale=RGB(235,239,244), blue=RGB(210,230,250), green=RGB(170,235,190);
    char t[160];
    if(!app||!app->sim){panel(dc,250,280,500,60,pale,"Open an assembly file to visualize the architecture");goto finish;}
    const CycleSnapshot *v=sim_snapshot(app->sim); bool cdb=false,mem=false,flush=false;
    for(size_t i=0;i<v->event_count;i++){CycleEventKind k=v->events[i].kind;if(k==EVENT_CDB_WRITE)cdb=true;if(k==EVENT_CACHE_ACCESS||k==EVENT_STORE_COMMIT)mem=true;if(k==EVENT_FLUSH)flush=true;}
    snprintf(t,sizeof t,"%s  |  Cycle %" PRIu64 "  |  %s",v->mode==MODE_TOMASULO?"Tomasulo architecture":"Regular pipeline - live scheduler view",v->cycle,v->halted?"Halted":"Ready");
    panel(dc,15,10,970,32,blue,t);
    panel(dc,300,55,280,26,pale,"Instruction queue");
    for(size_t i=0;i<5;i++){if(i<v->queue_count)instruction_text(&v->queue[i].instruction,t,sizeof t);else strcpy(t,"-");panel(dc,300,82+(int)i*23,280,23,i==0?blue:pale,t);}
    snprintf(t,sizeof t,"Queue entries: %zu (first five shown)",v->queue_count);panel(dc,300,198,280,23,pale,t);
    panel(dc,650,55,330,26,blue,"Register file (value / Qi)");
    for(int i=0;i<5;i++){int j=i==0?1:i==1?2:i==2?0:i==3?4:6;const RegisterView *reg=i<2?&v->integer[j]:&v->fp[j];char val[32];value_text(reg->value,val,sizeof val);snprintf(t,sizeof t,"%c%d    %s    /    %" PRIu64,i<2?'R':'F',j,val,reg->producer);panel(dc,650,82+i*23,330,23,reg->producer?RGB(255,225,155):pale,t);}
    wire(dc,440,221,440,245,gray);wire(dc,80,245,920,245,gray);
    wire(dc,815,197,815,230,gray);wire(dc,250,230,815,230,gray);
    UnitKind units[]={BUFFER_STORE,BUFFER_LOAD,STATION_FP_ADD,STATION_FP_MUL,STATION_INT,STATION_BRANCH};
    const char *labels[]={"Store buffers","Load buffers","FP add RS","FP mul RS","Integer RS","Branch RS"};
    const char *fu[]={"Memory / cache","Memory / cache","FP adders","FP multipliers","Integer ALU","Branch unit"};
    for(int k=0;k<6;k++){
        int x=15+k*163, center=x+77;arrow(dc,center,245,278,gray);panel(dc,x,280,154,26,blue,labels[k]);
        int n=0;size_t total=0;bool executing=false;
        for(size_t i=0;i<v->slot_count;i++){const SlotView *sl=&v->slots[i];if(sl->unit!=units[k])continue;total++;if(sl->status==SLOT_EXECUTING)executing=true;if(n>=5)continue;
            if(sl->status==SLOT_FREE)snprintf(t,sizeof t,"%zu  Free",sl->slot+1);else snprintf(t,sizeof t,"%zu  %s #%" PRIu64,sl->slot+1,isa_opcode_name(sl->opcode),sl->id);
            panel(dc,x,307+n*27,154,26,slot_color(sl->status),t);n++;}
        if(!n)panel(dc,x,307,154,26,pale,"No slots");
        snprintf(t,sizeof t,"%zu slots%s",total,total>5?" (first 5)":"");panel(dc,x,445,154,24,pale,t);
        arrow(dc,center,469,500,gray);panel(dc,x,502,154,36,executing||(k<2&&mem)?blue:pale,fu[k]);
        if(k!=0&&k!=5)arrow(dc,center,538,580,cdb?RGB(30,150,80):gray);
    }
    panel(dc,15,580,970,32,cdb?green:pale,cdb?"Common Data Bus (CDB) - write result this cycle":"Common Data Bus (CDB) - idle");
    wire(dc,985,596,995,596,gray);wire(dc,995,596,995,95,cdb?RGB(30,150,80):gray);wire(dc,995,95,980,95,gray);
    panel(dc,15,625,190,26,pale,"Free");panel(dc,210,625,190,26,RGB(255,225,155),"Waiting");panel(dc,405,625,190,26,blue,"Executing");panel(dc,600,625,190,26,green,"Waiting for CDB");panel(dc,795,625,190,26,RGB(220,200,250),"Held");
    snprintf(t,sizeof t,"Cache hits: %zu   |   Misses: %zu   |   %s",app->hits,app->misses,flush?"Wrong-path instructions flushed":"See Details for all slots, registers and events");panel(dc,15,665,970,32,flush?RGB(255,190,190):pale,t);
finish:
    SelectObject(dc,old);DeleteObject(font);EndPaint(w,&ps);return 0;
}
static void show_error(HWND w,const SimError *e)
{
    char text[256];
    if(e->source_line) snprintf(text,sizeof text,"Line %zu: %s",e->source_line,e->message);
    else snprintf(text,sizeof text,"%s",e->message);
    MessageBoxA(w,text,"Simulator Error",MB_OK|MB_ICONERROR);
}
/* Settings use key=value lines. Missing keys retain the starter defaults. */
static void default_settings(App *app)
{
    SimConfig c=starter_config(); char text[8192]={0};size_t used=0;
    append(text,sizeof text,&used,"; Edit values, then Apply / Restart\r\n; Instruction latencies\r\n");
    for(int i=0;i<OP_COUNT;i++) append(text,sizeof text,&used,"%s=%" PRIu64 "\r\n",isa_opcode_name((Opcode)i),c.latency[i]);
    append(text,sizeof text,&used,"\r\n; Station and buffer capacities\r\n");
    for(int i=0;i<UNIT_COUNT;i++) append(text,sizeof text,&used,"%s=%zu\r\n",unit_name((UnitKind)i),c.capacity[i]);
    append(text,sizeof text,&used,"Queue=%zu\r\n\r\n; Cache settings (bytes / cycles)\r\nCache size=%zu\r\nBlock size=%zu\r\nHit latency=%" PRIu64 "\r\nMiss penalty=%" PRIu64 "\r\n",c.queue_capacity,c.memory.cache_bytes,c.memory.block_bytes,c.memory.hit_latency,c.memory.miss_penalty);
    append(text,sizeof text,&used,"\r\n; Initial registers (R0 stays zero)\r\n");
    for(int i=0;i<32;i++) append(text,sizeof text,&used,"R%d=0\r\n",i);
    for(int i=0;i<32;i++) append(text,sizeof text,&used,"F%d=0.0\r\n",i);
    SetWindowTextA(app->settings,text);
}
static char *trim(char *s)
{
    while(isspace((unsigned char)*s)) s++;
    size_t n=strlen(s);while(n && isspace((unsigned char)s[n-1])) s[--n]=0;
    return s;
}
static bool number(const char *s,uint64_t *out)
{
    char *end;errno=0;
    if(!*s || *s=='-') return false;
    unsigned long long v=strtoull(s,&end,10);
    if(errno || *end || end==s) return false;
    *out=(uint64_t)v;return true;
}
static bool read_settings(HWND w,App *app,SimConfig *c,SimInitialState *initial)
{
    char text[16384];
    if(GetWindowTextLengthA(app->settings)>=(int)sizeof text) return false;
    GetWindowTextA(app->settings,text,sizeof text);
    *c=starter_config();c->initial_branch_counter=BR_STRONGLY_TAKEN;
    c->mode=SendMessageA(app->mode,CB_GETCURSEL,0,0)==1?MODE_IN_ORDER:MODE_TOMASULO;
    *initial=(SimInitialState){0};
    for(char *line=strtok(text,"\r\n");line;line=strtok(NULL,"\r\n")) {
        char *key=trim(line);if(!*key || *key==';') continue;
        char *eq=strchr(key,'=');if(!eq) goto invalid;
        *eq=0;key=trim(key);char *val=trim(eq+1);uint64_t v=0;bool found=false;
        if((key[0]=='R'||key[0]=='F') && isdigit((unsigned char)key[1])) {
            uint64_t idx;if(!number(key+1,&idx)||idx>=32) goto invalid;
            char *end;errno=0;
            if(key[0]=='F') {double f=strtod(val,&end);if(errno||end==val||*end||!isfinite(f)) goto invalid;initial->fp[idx]=f;}
            else {if(*val=='-') {long long x=strtoll(val,&end,10);if(errno||end==val||*end) goto invalid;v=(uint64_t)x;} else if(!number(val,&v)) goto invalid;
                if (idx == 0 && v != 0) {
                    goto invalid;
                }

initial->integer[idx] = v;
}
            continue;
        }
        if(!number(val,&v)) goto invalid;
        for(int i=0;i<OP_COUNT;i++) if(strcmp(key,isa_opcode_name((Opcode)i))==0) {if(!v||v>100000) goto invalid;c->latency[i]=v;found=true;break;}
        if(found) continue;
        for(int i=0;i<UNIT_COUNT;i++) if(strcmp(key,unit_name((UnitKind)i))==0) {if(!v||v>128) goto invalid;c->capacity[i]=(size_t)v;found=true;break;}
        if(found) continue;
        if(!strcmp(key,"Queue") && v>0 && v<=128) c->queue_capacity=(size_t)v;
        else if(!strcmp(key,"Cache size") && v>0 && v<=4096) c->memory.cache_bytes=(size_t)v;
        else if(!strcmp(key,"Block size") && v>0 && v<=4096) c->memory.block_bytes=(size_t)v;
        else if(!strcmp(key,"Hit latency") && v>0 && v<=100000) c->memory.hit_latency=v;
        else if(!strcmp(key,"Miss penalty") && v<=100000) c->memory.miss_penalty=v;
        else goto invalid;
        continue;
invalid: {
            char msg[256];snprintf(msg,sizeof msg,"Invalid setting: %.180s",key);
            MessageBoxA(w,msg,"Configuration",MB_OK|MB_ICONERROR);return false;
        }
    }
    if(c->memory.cache_bytes%c->memory.block_bytes!=0) {MessageBoxA(w,"Cache size must be a multiple of block size.","Configuration",MB_OK|MB_ICONERROR);return false;}
    return true;
}
/* Display the current simulator snapshot. */
static void render(App *app)
{
    InvalidateRect(app->diagram,NULL,FALSE);
    if(!app->sim) {SetWindowTextA(app->output,"Edit settings on the left, then open an assembly file.");return;}
    const CycleSnapshot *v=sim_snapshot(app->sim);
    size_t cap=262144,used=0;char *text=calloc(cap,1);if(!text)return;
#define A(...) append(text,cap,&used,__VA_ARGS__)
    A("%s | Cycle %" PRIu64 " | %s\r\n",v->mode==MODE_TOMASULO?"Tomasulo":"Regular Pipeline",v->cycle,v->halted?"Halted":"Ready");
    A("File: %s\r\nCache hits: %zu | misses: %zu\r\n",app->path,app->hits,app->misses);
    A("Branch counter (last resolved / initial): %u%u\r\n",(app->counter>>1)&1,app->counter&1);
    if(v->pending_branch.id) A("Pending branch ID %" PRIu64 ": %s, next PC %zu\r\n",v->pending_branch.id,v->pending_branch.predicted_taken?"Taken":"Not taken",v->pending_branch.predicted_next);
    A("\r\nINSTRUCTION QUEUE\r\n");
    for(size_t i=0;i<v->queue_count;i++){char ins[128];instruction_text(&v->queue[i].instruction,ins,sizeof ins);A("PC %-5zu %s\r\n",v->queue[i].pc,ins);}
    if(!v->queue_count) A("Empty\r\n");
    A("\r\nRESERVATION STATIONS / BUFFERS (or pipeline slot view)\r\n");
    A("%-15s %-4s %-12s %-8s %-6s %-10s %-10s %-6s %-6s %-7s %s\r\n","Unit","Slot","Status","Op","ID","Vj","Vk","Qj","Qk","Left","Address");
    for(size_t i=0;i<v->slot_count;i++){
        const SlotView *s=&v->slots[i];char a[32],b[32],addr[32]="-";
        value_text(s->operand[0].value,a,sizeof a);value_text(s->operand[1].value,b,sizeof b);
        if(s->status==SLOT_FREE||s->operand[0].producer) strcpy(a,"-");
        if(s->status==SLOT_FREE||s->operand[1].producer) strcpy(b,"-");
        if(s->status!=SLOT_FREE&&s->address_known) snprintf(addr,sizeof addr,"%" PRIu64,s->address);
        A("%-15s %-4zu %-12s %-8s %-6" PRIu64 " %-10s %-10s %-6" PRIu64 " %-6" PRIu64 " %-7" PRIu64 " %s\r\n",unit_name(s->unit),s->slot+1,status_name(s->status),s->status==SLOT_FREE?"-":isa_opcode_name(s->opcode),s->id,a,b,s->operand[0].producer,s->operand[1].producer,s->execution_cycles_left,addr);
    }
    A("\r\nCYCLE EVENTS\r\n");
    for(size_t i=0;i<v->event_count;i++){
        const CycleEvent *e=&v->events[i];A("%s | PC %zu | ID %" PRIu64,starter_event_name(e->kind),e->pc,e->id);
        if(e->stall!=STALL_NONE) A(" | %s",stall_name(e->stall));
        if(e->kind==EVENT_CACHE_ACCESS) A(" | hits %zu misses %zu",e->detail.cache.hits,e->detail.cache.misses);
        if(e->kind==EVENT_BRANCH_PREDICT) A(" | predicted %s",e->detail.prediction.predicted_taken?"Taken":"Not taken");
        if(e->kind==EVENT_BRANCH_RESOLVE) {const BranchResolution *r=&e->detail.resolution;A(" | actual %s | %s | bits %u%u | next PC %zu",r->actual_taken?"Taken":"Not taken",r->mispredicted?"Mispredicted":"Correct",((unsigned)r->updated_counter>>1)&1,(unsigned)r->updated_counter&1,r->correct_next);}
        A("\r\n");
    }
    A("\r\nINTEGER REGISTERS (value / producer)\r\n");
    for(size_t i=0;i<32;i++) A("R%-2zu %20" PRId64 " / %-6" PRIu64 "%s",i,(int64_t)v->integer[i].value.as.integer_bits,v->integer[i].producer,i%2?"\r\n":"   ");
    A("\r\nFP REGISTERS (value / producer)\r\n");
    for(size_t i=0;i<32;i++) A("F%-2zu %20.8g / %-6" PRIu64 "%s",i,v->fp[i].value.as.fp,v->fp[i].producer,i%2?"\r\n":"   ");
    A("\r\nCACHE | %zu lines | %zu bytes per block\r\n",v->cache_count,v->cache_block_bytes);
    for(size_t i=0;i<v->cache_count;i++){
        const CacheLineView *l=&v->cache[i];A("Line %zu | %s",i,l->valid?"Valid":"Invalid");
        if(l->valid){A(" | Base %" PRIu64 " | ",l->block_base);for(size_t j=0;j<v->cache_block_bytes;j++) A("%02X ",(unsigned)l->bytes[j]);}A("\r\n");
    }
    A("\r\nBACKING MEMORY (hex bytes in address order / double)\r\n");
    for(size_t a=0;a<app->config.memory.backing_bytes;a+=8){uint8_t bytes[8];if(!sim_read_memory(app->sim,(Address)a,bytes,8))break;uint64_t bits=0;double d;A("%4zu-%-4zu  ",a,a+7);for(size_t j=0;j<8;j++){bits|=(uint64_t)bytes[j]<<(8*j);A("%02X ",(unsigned)bytes[j]);}memcpy(&d,&bits,8);A(" | %.8g\r\n",d);}
#undef A
    SetWindowTextA(app->output,text);free(text);
    EnableWindow(app->step,!v->halted);EnableWindow(app->run,!v->halted);EnableWindow(app->reset,TRUE);
}
static void clear_stats(App *app){app->hits=app->misses=0;app->counter=BR_STRONGLY_TAKEN;}
static bool load_program(HWND w,App *app,const char *path)
{
    SimConfig c;SimInitialState initial;SimError e={0};
    if(!read_settings(w,app,&c,&initial))return false;
    double values[]={4,2,3,6,5,10,7,8,9,9};uint8_t bytes[80];
    for(size_t i=0;i<10;i++){uint64_t bits;memcpy(&bits,&values[i],8);for(size_t j=0;j<8;j++)bytes[i*8+j]=(uint8_t)(bits>>(8*j));}
    initial.memory_bytes=bytes;initial.memory_count=sizeof bytes;
    Program *p=program_load_file(path,&e);if(!p){show_error(w,&e);return false;}
    SimState *next=sim_create(&c,p,&initial,&e);program_destroy(p);if(!next){show_error(w,&e);return false;}
    sim_destroy(app->sim);app->sim=next;app->config=c;
    if(path!=app->path) snprintf(app->path,sizeof app->path,"%s",path);
    clear_stats(app);render(app);return true;
}
static void open_program(HWND w,App *app)
{
    char path[MAX_PATH]={0};OPENFILENAMEA d={.lStructSize=sizeof d,.hwndOwner=w,.lpstrFilter="Assembly and text files\0*.asm;*.txt\0All files\0*.*\0",.lpstrFile=path,.nMaxFile=MAX_PATH,.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR};
    if(GetOpenFileNameA(&d)) load_program(w,app,path);
}
static bool advance(HWND w,App *app)
{
    SimError e={0};if(!app->sim||sim_snapshot(app->sim)->halted)return false;
    SimStepResult result=sim_step(app->sim,&e);
    if(result==SIM_STEP_ERROR){render(app);EnableWindow(app->step,FALSE);EnableWindow(app->run,FALSE);show_error(w,&e);return false;}
    const CycleSnapshot *v=sim_snapshot(app->sim);
    for(size_t i=0;i<v->event_count;i++){const CycleEvent *event=&v->events[i];if(event->kind==EVENT_CACHE_ACCESS){app->hits+=event->detail.cache.hits;app->misses+=event->detail.cache.misses;}if(event->kind==EVENT_BRANCH_RESOLVE)app->counter=(unsigned)event->detail.resolution.updated_counter;}
    return true;
}
static HWND button(HWND w,const char *label,int id,int x,int width)
{
    HWND h=CreateWindowA("BUTTON",label,WS_CHILD|WS_VISIBLE|WS_TABSTOP,x,8,width,28,w,(HMENU)(INT_PTR)id,NULL,NULL);SendMessageA(h,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);return h;
}
static HWND edit(HWND w,bool readonly)
{
    HWND h=CreateWindowExA(WS_EX_CLIENTEDGE,"EDIT","",WS_CHILD|WS_VISIBLE|WS_TABSTOP|WS_VSCROLL|WS_HSCROLL|ES_MULTILINE|ES_AUTOVSCROLL|ES_AUTOHSCROLL|(readonly?ES_READONLY:0),0,0,1,1,w,NULL,NULL,NULL);
    SendMessageA(h,WM_SETFONT,(WPARAM)GetStockObject(ANSI_FIXED_FONT),TRUE);SendMessageA(h,EM_SETLIMITTEXT,readonly?262143:16383,0);return h;
}
static LRESULT CALLBACK window_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    App *app=(App *)GetWindowLongPtrA(w,GWLP_USERDATA);
    switch(msg){
    case WM_CREATE:{app=((CREATESTRUCTA *)lp)->lpCreateParams;SetWindowLongPtrA(w,GWLP_USERDATA,(LONG_PTR)app);
        HWND open=button(w,"Open assembly",UI_OPEN,8,108);app->step=button(w,"Step cycle",UI_STEP,124,90);app->reset=button(w,"Reset",UI_RESET,222,80);app->run=button(w,"Run",UI_RUN,310,80);HWND apply=button(w,"Apply / Restart",UI_APPLY,398,120);
        app->mode=CreateWindowA("COMBOBOX","",WS_CHILD|WS_VISIBLE|WS_TABSTOP|CBS_DROPDOWNLIST,526,8,180,150,w,(HMENU)(INT_PTR)UI_MODE,NULL,NULL);
        SendMessageA(app->mode,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);SendMessageA(app->mode,CB_ADDSTRING,0,(LPARAM)"Tomasulo");SendMessageA(app->mode,CB_ADDSTRING,0,(LPARAM)"Regular Pipeline");SendMessageA(app->mode,CB_SETCURSEL,0,0);
        app->settings=edit(w,false);app->output=edit(w,true);if(!open||!apply||!app->step||!app->reset||!app->run||!app->mode||!app->settings||!app->output)return -1;
        app->diagram=CreateWindowA("TomasuloDiagram","",WS_CHILD|WS_VISIBLE,0,0,1,1,w,NULL,NULL,NULL);
        app->toggle=button(w,"Details",UI_VIEW,714,100);if(!app->diagram||!app->toggle)return -1;app->graphical=true;ShowWindow(app->output,SW_HIDE);
        default_settings(app);EnableWindow(app->step,FALSE);EnableWindow(app->reset,FALSE);EnableWindow(app->run,FALSE);render(app);return 0;}
    case WM_SIZE:if(app&&app->output){int width=LOWORD(lp),height=HIWORD(lp),left=width/4;if(left<220)left=220;if(left>340)left=340;MoveWindow(app->settings,8,44,left,height>52?height-52:1,TRUE);MoveWindow(app->output,left+16,44,width>left+24?width-left-24:1,height>52?height-52:1,TRUE);MoveWindow(app->diagram,left+16,44,width>left+24?width-left-24:1,height>52?height-52:1,TRUE);}return 0;
    case WM_COMMAND:if(!app)break;switch(LOWORD(wp)){
        case UI_VIEW:app->graphical=!app->graphical;ShowWindow(app->diagram,app->graphical?SW_SHOW:SW_HIDE);ShowWindow(app->output,app->graphical?SW_HIDE:SW_SHOW);SetWindowTextA(app->toggle,app->graphical?"Details":"Architecture");return 0;
        case UI_OPEN:open_program(w,app);return 0;
        case UI_APPLY:if(app->path[0])load_program(w,app,app->path);else open_program(w,app);return 0;
        case UI_MODE:if(HIWORD(wp)==CBN_SELCHANGE&&app->path[0]&&!load_program(w,app,app->path))SendMessageA(app->mode,CB_SETCURSEL,app->config.mode==MODE_IN_ORDER?1:0,0);return 0;
        case UI_STEP:if(advance(w,app))render(app);return 0;
        case UI_RUN:if(app->sim){int i;for(i=0;i<10000;i++){if(!advance(w,app))break;if(sim_snapshot(app->sim)->halted)break;}if(i==10000||sim_snapshot(app->sim)->halted){render(app);if(i==10000)MessageBoxA(w,"Paused after 10000 cycles.","Cycle limit",MB_OK|MB_ICONWARNING);}}return 0;
        case UI_RESET:if(app->sim){SimError e={0};if(sim_reset(app->sim,&e)){clear_stats(app);render(app);}else show_error(w,&e);}return 0;
    }break;
    case WM_DESTROY:PostQuitMessage(0);return 0;
    }
    return DefWindowProcA(w,msg,wp,lp);
}
int WINAPI WinMain(HINSTANCE instance,HINSTANCE previous,LPSTR command_line,int show)
{
    (void)previous;(void)command_line;(void)show;
    const char name[]="TomasuloStarterWindow";
    WNDCLASSA wc={.lpfnWndProc=window_proc,.hInstance=instance,.hCursor=LoadCursor(NULL,IDC_ARROW),.hbrBackground=(HBRUSH)(COLOR_WINDOW+1),.lpszClassName=name};
    if(!RegisterClassA(&wc))return 1;
    WNDCLASSA diagram_class={.lpfnWndProc=diagram_proc,.hInstance=instance,.hCursor=LoadCursor(NULL,IDC_ARROW),.lpszClassName="TomasuloDiagram"};
    if(!RegisterClassA(&diagram_class))return 1;
    App app={0};HWND w=CreateWindowA(name,"Tomasulo and Regular Pipeline Simulator",WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,1200,800,NULL,NULL,instance,&app);if(!w)return 1;
    ShowWindow(w,SW_SHOWMAXIMIZED);MSG msg;BOOL status;while((status=GetMessageA(&msg,NULL,0,0))>0){TranslateMessage(&msg);DispatchMessageA(&msg);}sim_destroy(app.sim);return status<0?1:(int)msg.wParam;
}
