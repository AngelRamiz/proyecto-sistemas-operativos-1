#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
  #include <windows.h>
  static void tiny_sleep_ms(unsigned ms){ Sleep(ms); }
  #define STRICMP _stricmp
  static void wait_on_exit(void){
      
      fflush(stdout);
      system("pause");
  }
#else
  #include <unistd.h>
  #include <strings.h>
  static void tiny_sleep_ms(unsigned ms){ usleep(ms*1000); }
  #define STRICMP strcasecmp
#endif

/* Utilidades */
static void trim(char *s){
    if(!s) return;
    size_t n = strlen(s);
    while(n>0 && (s[n-1]=='\n' || s[n-1]=='\r' || isspace((unsigned char)s[n-1]))) s[--n]='\0';
    char *p = s;
    while(*p && isspace((unsigned char)*p)) p++;
    if(p!=s) memmove(s,p,strlen(p)+1);
}

/* va a leer un valor entero de una linea con clave */
static int parse_header_value(const char *line, const char *clave){
    if(!line || !clave) return -1;
    char buf[256];
    strncpy(buf, line, sizeof(buf)-1);
    buf[sizeof(buf)-1] = '\0';
    char *p = buf;
    while(*p && isspace((unsigned char)*p)) p++;
    size_t klen = strlen(clave);
#ifdef _WIN32
    if (_strnicmp(p, clave, klen) != 0) return -1;
#else
    if (strncasecmp(p, clave, klen) != 0) return -1;
#endif
    p += klen;
    while(*p && (isspace((unsigned char)*p) || *p==':' || *p=='=')) p++;
    if(*p=='[' || *p=='(') p++;
    int value = -1;
    if(sscanf(p, "%d", &value)==1) return value;
    return -1;
}

/* Modelo y cola */
typedef struct Proceso{
    int pid, ppid;
    char pc[64];
    int registros, tam, hilos, quantum, iteraciones;
    int cpu_ticks, turnos;
} Proceso;

typedef struct Nodo{
    Proceso proc;
    struct Nodo *sig;
} Nodo;

typedef struct {
    Nodo *frente, *fondo;
    size_t n;
} Cola;

static void cola_init(Cola *q){ q->frente=q->fondo=NULL; q->n=0; }
static int  cola_vacia(Cola *q){ return q->n==0; }

static void cola_push(Cola *q, Proceso p){
    Nodo *node=(Nodo*)malloc(sizeof(Nodo));
    if(!node){ fprintf(stderr,"[ERROR] sin memoria\n"); exit(1); }
    node->proc=p; node->sig=NULL;
    if(!q->fondo) q->frente=q->fondo=node;
    else { q->fondo->sig=node; q->fondo=node; }
    q->n++;
}
static Proceso cola_pop(Cola *q){
    if(cola_vacia(q)){ fprintf(stderr,"[ERROR] pop en cola vacia\n"); exit(1); }
    Nodo *node=q->frente;
    Proceso p=node->proc;
    q->frente=node->sig;
    if(!q->frente) q->fondo=NULL;
    free(node); q->n--; return p;
}
static void cola_print(Cola *q){
    printf("Ready(%zu): ", q->n);
    for(Nodo *it=q->frente; it; it=it->sig)
        printf("[PID=%d it=%d q=%d] ", it->proc.pid, it->proc.iteraciones, it->proc.quantum);
    printf("\n");
}

/* rocesos */
static int parse_linea_proceso(const char *line, Proceso *out){
    char buf[256]; strncpy(buf,line,sizeof(buf)-1); buf[sizeof(buf)-1]='\0';
    char *tok, *rest=buf, *campos[8]; int k=0;
    while((tok=strtok(k==0?rest:NULL,"|")) && k<8){ trim(tok); campos[k++]=tok; }
    if(k!=8) return 0;
    out->pid=atoi(campos[0]);
    out->ppid=atoi(campos[1]);
    strncpy(out->pc,campos[2],sizeof(out->pc)-1); out->pc[sizeof(out->pc)-1]='\0';
    out->registros=atoi(campos[3]);
    out->tam=atoi(campos[4]);
    out->hilos=atoi(campos[5]);
    out->quantum=atoi(campos[6]);
    out->iteraciones=atoi(campos[7]);
    out->cpu_ticks=0; out->turnos=0;
    return 1;
}

/* simulacion */
typedef enum { MODE_RR=0, MODE_FIFO=1 } Mode;

typedef struct Slot{
    int ocupado;
    Proceso p;
    int q_restante;
    int modo_fifo;
} Slot;

static void simular(Cola *ready, int procesadores, int hilos, int delay_ms, Mode mode, int max_ticks,
                    Proceso **out_terminados, int *out_nterm){
    const int capacidad=(procesadores>0?procesadores:1)*(hilos>0?hilos:1);
    Slot *slots=(Slot*)calloc((size_t)capacidad,sizeof(Slot));
    if(!slots){ fprintf(stderr,"[ERROR] sin memoria slots\n"); exit(1); }

    Proceso *terminados=NULL; int nterm=0, capterm=0;
    int tick=0;

    printf("--- INICIO SIMULACION %s ---\n", mode==MODE_RR?"RR":"FIFO");
    printf("Capacidad concurrente: %d (Procesadores=%d, Hilos=%d)\n\n", capacidad, procesadores, hilos);

    for(;;){
        if(max_ticks>0 && tick>=max_ticks) break;

        /* Asignacion a cpus libres */
        for(int i=0;i<capacidad;++i){
            if(!slots[i].ocupado && !cola_vacia(ready)){
                Proceso p=cola_pop(ready);
                if(p.quantum<=0) p.quantum=1;
                if(p.iteraciones<=0) p.iteraciones=1;
                slots[i].p=p; slots[i].ocupado=1;
                slots[i].modo_fifo=(mode==MODE_FIFO);
                slots[i].q_restante=(mode==MODE_RR ? (p.quantum>0?p.quantum:1) : -1);
                slots[i].p.turnos++;
            }
        }

        int activos=0; for(int i=0;i<capacidad;++i) if(slots[i].ocupado){ activos=1; break; }
        if(!activos && cola_vacia(ready)) break;

        /* Estado */
        printf("---- Tick %d ----\n", tick);
        printf("%-6s | %-6s | %-12s | %-6s | %-6s | %-6s\n",
               "CPU","PID","Nombre","qRest","it","ticks");
        printf("----------------------------------------------------------------\n");
        for(int i=0;i<capacidad;++i){
            if(slots[i].ocupado){
                char qbuf[16];
                if(slots[i].modo_fifo) strcpy(qbuf,"FIFO");
                else snprintf(qbuf,sizeof(qbuf),"%d",(slots[i].q_restante>=0?slots[i].q_restante:0));
                printf("%-6d | %-6d | %-12s | %-6s | %-6d | %-6d\n",
                        i, slots[i].p.pid, slots[i].p.pc, qbuf, slots[i].p.iteraciones, slots[i].p.cpu_ticks);
            }else{
                printf("%-6d | %-6s | %-12s | %-6s | %-6s | %-6s\n", i,"---","---","---","---","---");
            }
        }
        cola_print(ready);

        /* Avanzar tick */
        for(int i=0;i<capacidad;++i){
            if(!slots[i].ocupado) continue;
            slots[i].p.cpu_ticks++;

            if(mode==MODE_RR){
                slots[i].q_restante--;
                if(slots[i].q_restante<=0){
                    slots[i].p.iteraciones--;
                    Proceso fin=slots[i].p; slots[i].ocupado=0;
                    if(fin.iteraciones>0){
                        cola_push(ready,fin);
                    }else{
                        if(nterm==capterm){ capterm=capterm?capterm*2:8; terminados=(Proceso*)realloc(terminados,sizeof(Proceso)*(size_t)capterm); }
                        terminados[nterm++]=fin;
                        printf("PID=%d TERMINADO (ticks=%d, turnos=%d)\n",fin.pid,fin.cpu_ticks,fin.turnos);
                    }
                }
            }else{ /* FIFO */
                slots[i].p.iteraciones--;
                if(slots[i].p.iteraciones<=0){
                    Proceso fin=slots[i].p; slots[i].ocupado=0;
                    if(nterm==capterm){ capterm=capterm?capterm*2:8; terminados=(Proceso*)realloc(terminados,sizeof(Proceso)*(size_t)capterm); }
                    terminados[nterm++]=fin;
                    printf("PID=%d TERMINADO (ticks=%d, turnos=%d)\n",fin.pid,fin.cpu_ticks,fin.turnos);
                }
            }
        }

        if(delay_ms>0) tiny_sleep_ms((unsigned)delay_ms);
        tick++;
    }

    printf("\n--- FIN SIMULACION ---\n");
    printf("Ticks totales: %d | Procesos terminados: %d\n", tick, nterm);

    if(nterm>0){
        printf("\n%-6s | %-12s | %-6s | %-6s\n","PID","Nombre","Ticks","Turnos");
        printf("-----------------------------------------------\n");
        for(int i=0;i<nterm;++i)
            printf("%-6d | %-12s | %-6d | %-6d\n",terminados[i].pid,terminados[i].pc,terminados[i].cpu_ticks,terminados[i].turnos);
    }

    *out_terminados = terminados;   /* el caller libera */
    *out_nterm      = nterm;
    free(slots);
}

/* Exportaa CSV */
static int export_csv_from_memory(const char *path, const Proceso *arr, int n){
    FILE *csv=fopen(path,"w");
    if(!csv) return 0;
    fprintf(csv,"PID,Nombre,CPU_Ticks,Turnos,Registros,Tamano,Hilos,Quantum,PPID\n");
    for(int i=0;i<n;++i)
        fprintf(csv,"%d,%s,%d,%d,%d,%d,%d,%d,%d\n",
            arr[i].pid,arr[i].pc,arr[i].cpu_ticks,arr[i].turnos,
            arr[i].registros,arr[i].tam,arr[i].hilos,arr[i].quantum,arr[i].ppid);
    fclose(csv); return 1;
}

/* el menu interactivo */
static void menu_interactivo(Mode *mode, int *delay_ms, int *max_ticks, int *want_csv, char *csv_path, size_t csv_sz){
    char buf[128];
    printf(" --- MENU --- \n");
    printf("1) Modo (0=RR, 1=FIFO) [%d]: ", *mode==MODE_RR?0:1);
    if(fgets(buf,sizeof(buf),stdin)){ int v=atoi(buf); if(v==0||v==1) *mode=(v==0?MODE_RR:MODE_FIFO); }

    printf("2) Delay ms por tick (0=instantaneo) [%d]: ", *delay_ms);
    if(fgets(buf,sizeof(buf),stdin)){ int v=atoi(buf); if(v>=0) *delay_ms=v; }

    printf("3) Max ticks (0=hasta terminar) [%d]: ", *max_ticks);
    if(fgets(buf,sizeof(buf),stdin)){ int v=atoi(buf); if(v>=0) *max_ticks=v; }

    printf("4) Exportar CSV? (0=no, 1=si) [0]: ");
    int vcsv=0;
    if(fgets(buf,sizeof(buf),stdin)){ int v=atoi(buf); vcsv=(v?1:0); }
    *want_csv=vcsv;

    if(vcsv){
        printf("   Ruta CSV [metrics.csv]: ");
        if(fgets(buf,sizeof(buf),stdin)){
            trim(buf);
            if(buf[0]=='\0') strncpy(csv_path,"metrics.csv",csv_sz-1);
            else strncpy(csv_path,buf,csv_sz-1);
        }else{
            strncpy(csv_path,"metrics.csv",csv_sz-1);
        }
        csv_path[csv_sz-1]='\0';
    }
}

/* Main */
static void print_usage(const char *exe){
    printf("Uso: %s [--mode=rr|fifo] [--delay=MS] [--ticks=N] [--csv=RUTA] [--interactive]\n", exe);
}

int main(int argc, char **argv){
    Mode mode=MODE_RR; int delay_ms=120; int max_ticks=0; int interactive=0;
    char csv_path[260]={0}; int want_csv=0;

    for(int i=1;i<argc;++i){
        if(strncmp(argv[i],"--mode=",7)==0){
            const char *v=argv[i]+7;
            if(STRICMP(v,"rr")==0) mode=MODE_RR;
            else if(STRICMP(v,"fifo")==0) mode=MODE_FIFO;
            else { print_usage(argv[0]); return 1; }
        }else if(strncmp(argv[i],"--delay=",8)==0){
            delay_ms=atoi(argv[i]+8); if(delay_ms<0) delay_ms=0;
        }else if(strncmp(argv[i],"--ticks=",8)==0){
            max_ticks=atoi(argv[i]+8); if(max_ticks<0) max_ticks=0;
        }else if(strncmp(argv[i],"--csv=",6)==0){
            strncpy(csv_path,argv[i]+6,sizeof(csv_path)-1); csv_path[sizeof(csv_path)-1]='\0'; want_csv=1;
        }else if(strcmp(argv[i],"--interactive")==0){
            interactive=1;
        }else{
            print_usage(argv[0]); return 1;
        }
    }

    FILE *f=fopen("config.txt","r");
    if(!f){ fprintf(stderr,"[ERROR] No se pudo abrir config.txt\n"); return 1; }

    char line[256];
    int procesadores=-1, hilos=-1;

    /* Cabecera */
    for(int i=0; i<64 && !feof(f); ++i){
        if(!fgets(line,sizeof(line),f)) break;
        char tmp[256]; strncpy(tmp,line,sizeof(tmp)-1); tmp[sizeof(tmp)-1]='\0';
        trim(tmp);
        if(tmp[0]=='#' || tmp[0]=='\0') continue;

        int v=parse_header_value(tmp,"Procesadores");
        if(v>=0) procesadores=v;

        v=parse_header_value(tmp,"Hilos");
        if(v>=0) hilos=v;

        if(procesadores>=0 && hilos>=0) break;
    }
    if(procesadores<0 || hilos<0){
        fprintf(stderr,"[ERROR] Cabecera invalida. Se requieren lineas de Procesadores y Hilos\n");
        fclose(f); return 1;
    }

    /* Procesos */
    Cola ready; cola_init(&ready);
    while(fgets(line,sizeof(line),f)){
        trim(line);
        if(line[0]=='\0' || line[0]=='#') continue;
        Proceso p;
        if(parse_linea_proceso(line,&p)){
            if(p.quantum<=0) p.quantum=1;
            if(p.iteraciones<=0) p.iteraciones=1;
            cola_push(&ready,p);
        }else{
            fprintf(stderr,"[WARN] Linea ignorada: %s\n", line);
        }
    }
    fclose(f);

    printf("--- Configuracion cargada ---\n");
    printf("Procesadores: %d\nHilos:       %d\nProcesos:    %zu\n\n", procesadores, hilos, ready.n);

    if(interactive || argc==1){
        menu_interactivo(&mode,&delay_ms,&max_ticks,&want_csv,csv_path,sizeof(csv_path));
    }

    Proceso *terminados=NULL; int nterm=0;
    simular(&ready, procesadores, hilos, delay_ms, mode, max_ticks, &terminados, &nterm);

    if(want_csv){
        if(csv_path[0]=='\0') strncpy(csv_path,"metrics.csv",sizeof(csv_path)-1);
        csv_path[sizeof(csv_path)-1]='\0';
        if(export_csv_from_memory(csv_path, terminados, nterm))
            printf("\n[OK] CSV exportado a: %s\n", csv_path);
        else
            printf("\n[WARN] No se pudo exportar CSV a: %s\n", csv_path);
    }

    free(terminados);

#ifdef _WIN32
    if(argc==1 || interactive) wait_on_exit();
#endif

    return 0;
}