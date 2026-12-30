namespace N {
  export const flag = true;
  export const v = flag ? 1 : 2;
  export const obj = { flag, k: flag };
  export let counter = 0;
  export const bump = () => { counter++; };
}
