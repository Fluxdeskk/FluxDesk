#pragma once
// Runs a model on the processor, one picture at a time.
#include "model.h"
#include <memory>
#include <span>
#include <vector>

namespace hand {
struct Kernels;
const Kernels &kernels();
class Helpers;
class Net {
public:
    // Throws std::runtime_error for a model that it cannot run. The file that
    // the model came from is not needed after that.
    explicit Net(const Model &model,const Kernels &with=kernels());
    int side() const {return values.front().width;} // Of the picture, which is square.
    float *input() {return values.front().data;}    // Red, green and blue from 0 to 1, row by row.
    void run(Helpers *helpers=nullptr);
    int outputs() const {return int(results.size());}
    std::span<const float> output(int i) const;
private:
    using Kind=Model::Kind;
    using Act=Model::Act;
    struct Value {
        int height=0,width=0,channels=0,store=-1; // Its place in `stores`.
        float *data=nullptr;
        size_t size() const {return size_t(height)*width*channels;}
    };
    struct Step {
        Kind kind{};
        Act act{};
        int kernel=1,stride=1,top=0,left=0,a=0,b=0,out=0;
        size_t weights=0;
        int rows=0,each=0; // What its parts share, and how many of them each part takes.
    };
    // Memory that starts where the processor likes it.
    struct Free {void operator()(float *p) const;};
    using Room=std::unique_ptr<float[],Free>;
    static Room room(size_t count);
    void place(); // Values share memory once nothing needs the earlier one.
    int panelFor(int channels) const;
    void share(Step &step) const;
    void part(const Step &step,int from,int until,float *scratch);
    void convolve(const Step &step,int from,int until,float *scratch);
    void blur(const Step &step,int from,int until,float *scratch);
    void pool(const Step &step,int from,int until);
    void resize(const Step &step,int from,int until,float *scratch);
    void mean(const Step &step);
    const Kernels &kernel;
    std::vector<Value> values;
    std::vector<Step> steps;
    std::vector<int> results,parts;
    std::vector<Room> stores;
    Room weights,scratch; // Each thread has a piece of the scratch room.
    size_t piece=0;
};
}
